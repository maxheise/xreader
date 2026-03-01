/* this file is part of xreader, a mate document viewer
 *
 *  Copyright (C) 2014 Avishkar Gupta
 *  Based on ev-view.c, also a part of xreader, a mate document viewer.
 *
 * Xreader is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Xreader is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

#include "config.h"

#if ENABLE_EPUB || ENABLE_MARKDOWN
#define G_LOG_DOMAIN "XreaderWebView"
#include <glib/gi18n-lib.h>
#include <gtk/gtk.h>
#include <stdlib.h>

#include <webkit2/webkit2.h>

#include "ev-web-view.h"
#include "ev-document-model.h"
#include "ev-jobs.h"
#include "ev-document-misc.h"

#define EV_WEB_VIEW_CLASS(klass)    (G_TYPE_CHECK_CLASS_CAST ((klass), EV_TYPE_WEB_VIEW, EvWebViewClass))
#define EV_IS_WEB_VIEW_CLASS(klass) (G_TYPE_CHECK_CLASS_TYPE ((klass), EV_TYPE_WEB_VIEW))
#define EV_WEB_VIEW_GET_CLASS(obj)  (G_TYPE_INSTANCE_GET_CLASS ((obj), EV_TYPE_WEB_VIEW, EvWebViewClass))

/* Zoom bounds and step size for web document zoom.
 * Minimum 50% allows zooming out for overview.
 * Maximum 400% provides enough magnification for
 * accessibility.  Step size 0.1 matches the existing
 * EvView zoom behavior. */
#define EV_WEB_VIEW_MIN_ZOOM_LEVEL  0.5
#define EV_WEB_VIEW_MAX_ZOOM_LEVEL  4.0
#define EV_WEB_VIEW_ZOOM_STEP       0.1

/* Typographic point: 1 pt = 1/72 inch.  Used for
 * DPI conversion between WebKit's raw zoom level
 * and EvDocumentModel's DPI-normalized scale. */
#define POINTS_PER_INCH             72.0

 typedef enum {
 	EV_WEB_VIEW_FIND_NEXT,
 	EV_WEB_VIEW_FIND_PREV
 } EvWebViewFindDirection;

typedef struct _SearchParams {
	gboolean case_sensitive;
	gchar*   search_string;
	EvWebViewFindDirection direction;
	gboolean search_jump;
	gint     on_result;
	guint   *results;
}SearchParams;

struct _EvWebView
{
	WebKitWebView web_view;
	EvDocument *document;
	EvDocumentModel *model;
	gint current_page;
	gboolean inverted_stylesheet ;
	gboolean fullscreen;
	SearchParams *search;
	WebKitFindController *findcontroller;
	WebKitFindOptions findoptions;
	gdouble zoom_level;
	gchar *hlink;
	gboolean updating_zoom;  /* reentrancy guard for zoom sync */
};

struct _EvWebViewClass 
{
	WebKitWebViewClass base_class;
};

/*** Callbacks ***/
static void       ev_web_view_change_page                   (EvWebView          *webview,
						          							 gint                new_page);

static void       ev_web_view_page_changed_cb               (EvDocumentModel     *model,
														      gint                 old_page,
															  gint                 new_page,
														      EvWebView           *webview);
/*** GObject ***/
static void       ev_web_view_dispose                       (GObject             *object);

static void       ev_web_view_finalize						(GObject             *object);
static void       ev_web_view_class_init                    (EvWebViewClass      *klass);
static void       ev_web_view_init                          (EvWebView           *webview);

G_DEFINE_TYPE (EvWebView, ev_web_view, WEBKIT_TYPE_WEB_VIEW)

#define EV_WEB_VIEW_PAGE_BASE_URI "base-uri"

static void
ev_web_view_load_page_content (EvWebView *webview,
                               EvPage    *page)
{
	const gchar *base_uri =
		g_object_get_data (G_OBJECT (page),
		                   EV_WEB_VIEW_PAGE_BASE_URI);
	g_debug ("load_page_content: base_uri=%s html_len=%zu",
		 base_uri ? base_uri : "(null)",
		 page->backend_page ? strlen ((gchar *)page->backend_page) : 0);
	if (base_uri) {
		webkit_web_view_load_html (
			WEBKIT_WEB_VIEW (webview),
			(gchar *)page->backend_page,
			base_uri);
	} else {
		webkit_web_view_load_uri (
			WEBKIT_WEB_VIEW (webview),
			(gchar *)page->backend_page);
	}
}

static void
web_view_update_range_and_current_page (EvWebView *webview)
{
	g_return_if_fail(EV_IS_WEB_VIEW(webview));
	
	if (ev_document_get_n_pages (webview->document) <= 0)
		return;

	ev_document_model_set_page(webview->model, 0);
	webview->current_page = 0;
	EvPage *webpage = ev_document_get_page(webview->document,0);
	ev_web_view_load_page_content(webview, webpage);
	g_object_unref(webpage);
}

static void
ev_web_view_dispose (GObject *object)
{
	EvWebView *webview = EV_WEB_VIEW (object);

	if (webview->document) {
		g_object_unref(webview->document);
		webview->document = NULL ;
	}

	if (webview->model) {
		g_object_unref(webview->model);
		webview->model = NULL;
	}
	
	if (webview->hlink) {
		g_free(webview->hlink);
		webview->hlink = NULL;
	}

	if (webview->search) {
		g_free(webview->search);
		webview->search = NULL;
	}

	G_OBJECT_CLASS (ev_web_view_parent_class)->dispose (object);
}

static void
ev_web_view_class_init (EvWebViewClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = ev_web_view_finalize;
	G_OBJECT_CLASS(klass)->dispose = ev_web_view_dispose;
}

static gboolean
on_decide_policy (WebKitWebView           *web_view,
                  WebKitPolicyDecision    *decision,
                  WebKitPolicyDecisionType type,
                  gpointer                user_data)
{
	if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION ||
	    type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
		WebKitNavigationAction *action;
		WebKitURIRequest *request;
		const gchar *uri;

		action = webkit_navigation_policy_decision_get_navigation_action (
			WEBKIT_NAVIGATION_POLICY_DECISION (decision));
		request = webkit_navigation_action_get_request (action);
		uri = webkit_uri_request_get_uri (request);

		g_debug ("policy decision: type=%d uri=%s", type, uri);

		/* Allow file:// navigation (EPUB uses temp dirs).
		 *
		 * Allow data: only for programmatic navigation
		 * (WEBKIT_NAVIGATION_TYPE_OTHER), which is how
		 * xreader loads markdown content and handles
		 * sidebar heading clicks via
		 * webkit_web_view_load_uri().  Block data: for
		 * link-clicked navigation to prevent a crafted
		 * document from navigating to an attacker-
		 * controlled data: page.
		 *
		 * Block all remote schemes (http, https, ftp,
		 * etc.) unconditionally. */
		if (g_str_has_prefix (uri, "file://")) {
			g_debug ("policy: uri=%s action=allow", uri);
			return FALSE;
		}

		if (g_str_has_prefix (uri, "data:")) {
			WebKitNavigationType nav_type =
				webkit_navigation_action_get_navigation_type (
					action);
			if (nav_type == WEBKIT_NAVIGATION_TYPE_OTHER) {
				g_debug ("policy: uri=%s action=allow", uri);
				return FALSE;
			}
		}

		g_debug ("policy: uri=%s action=block", uri);
		webkit_policy_decision_ignore (decision);
		return TRUE;
	}
	return FALSE;
}

static void
on_resource_failed (WebKitWebResource *resource,
		    GError            *error,
		    gpointer           user_data)
{
	g_debug ("resource failed: uri=%s error=%s",
		 webkit_web_resource_get_uri (resource),
		 error ? error->message : "(null)");
}

static void
on_load_changed_log (WebKitWebView   *web_view,
		     WebKitLoadEvent  event,
		     gpointer         user_data)
{
	const gchar *names[] = {
		"STARTED", "REDIRECTED",
		"COMMITTED", "FINISHED"
	};
	g_debug ("load event: %s uri=%s",
		 names[event],
		 webkit_web_view_get_uri (web_view));
}

/*
 * on_resource_load_started:
 *
 * Defense-in-depth filter for subresource loads.
 * Allows file://, data:, and about: URIs.  Redirects
 * everything else (http, https, ftp, etc.) to
 * about:blank, preventing remote subresource loading.
 * CSP meta tag (F4 in markdown-document.c) is the
 * primary defense; this handler is a backup layer.
 */
static void
on_resource_load_started (WebKitWebView     *web_view,
                          WebKitWebResource *resource,
                          WebKitURIRequest  *request,
                          gpointer           user_data)
{
	const gchar *uri = webkit_uri_request_get_uri (request);

	g_debug ("resource load: uri=%s", uri);

	g_signal_connect (resource, "failed",
			  G_CALLBACK (on_resource_failed), NULL);

	if (g_str_has_prefix (uri, "file://") ||
	    g_str_has_prefix (uri, "data:") ||
	    g_str_has_prefix (uri, "about:"))
		return;

	g_debug ("resource blocked: uri=%s", uri);
	webkit_uri_request_set_uri (request, "about:blank");
}

static void
ev_web_view_init (EvWebView *webview)
{
	gtk_widget_set_can_focus (GTK_WIDGET (webview), TRUE);

	gtk_widget_set_has_window (GTK_WIDGET (webview), TRUE);

	g_signal_connect (webview, "decide-policy",
		G_CALLBACK (on_decide_policy), NULL);
	g_signal_connect (webview, "resource-load-started",
		G_CALLBACK (on_resource_load_started), NULL);
	g_signal_connect (webview, "load-changed",
		G_CALLBACK (on_load_changed_log), NULL);

	webview->current_page = 0;

	webview->search = g_new0(SearchParams, 1);
	webview->search->search_string = NULL;

	webview->search->on_result = -1 ;
	webview->search->results = NULL;
	webview->search->search_jump = TRUE ;
	
	webview->fullscreen = FALSE;
	webview->inverted_stylesheet = FALSE;
	webview->hlink = NULL;
}

static void
ev_web_view_finalize (GObject *object)
{
	G_OBJECT_CLASS(ev_web_view_parent_class)->finalize(object);
}

/*** Callbacks ***/

static void
ev_web_view_change_page (EvWebView *webview,
		         gint    new_page)
{
#if 0 /* FIXME: remove before upstream PR */
	g_print ("[NIGHT-DBG] ev-web-view.c: "
		 "change_page: page=%d, "
		 "model inverted=%d\n",
		 new_page,
		 ev_document_model_get_inverted_colors (
			 webview->model));
#endif
	g_return_if_fail(EV_IS_WEB_VIEW(webview));
	
	EvDocumentClass *klass = EV_DOCUMENT_GET_CLASS(webview->document);

	webview->current_page = new_page;
	ev_document_model_set_page(webview->model,new_page);
	webkit_find_controller_search_finish(webview->findcontroller);
	if (webview->hlink) {
		webkit_web_view_load_uri(WEBKIT_WEB_VIEW(webview),(gchar*)webview->hlink);
		g_free(webview->hlink);
		webview->hlink = NULL;
	}
	else {
		EvPage *page = klass->get_page(webview->document,new_page);
		ev_web_view_load_page_content(webview, page);
		g_object_unref (page);
	}
}

static void
ev_web_view_page_changed_cb (EvDocumentModel *model,
			     gint             old_page,
			     gint     	      new_page,
			     EvWebView       *webview)
{
	if (!webview->document)
		return;

	if (webview->current_page != new_page) {
		ev_web_view_change_page (webview, new_page);
	} else {
		EvPage *page = ev_document_get_page(webview->document,
		                                    new_page);
		ev_web_view_load_page_content(webview, page);
		g_object_unref(page);
	}
}

GtkWidget*
ev_web_view_new (void)
{
	GtkWidget *webview;
	WebKitWebsiteDataManager *data_mgr;
	WebKitWebContext *ctx;

	/* F6: Ephemeral data manager prevents persistent
	 * state (cookies, caches, local storage) from
	 * surviving across sessions.
	 * F10: Sandbox provides OS-level process isolation
	 * for the WebKit rendering subprocess. */
	data_mgr = webkit_website_data_manager_new_ephemeral ();
	g_debug ("ephemeral data manager created");
	ctx = webkit_web_context_new_with_website_data_manager (
		data_mgr);
	webkit_web_context_set_sandbox_enabled (ctx, TRUE);
	g_debug ("sandbox enabled on web context");

	webview = g_object_new (EV_TYPE_WEB_VIEW,
	                        "web-context", ctx,
	                        NULL);

	g_object_unref (ctx);
	g_object_unref (data_mgr);

	{
		WebKitSettings *s = webkit_web_view_get_settings (
			WEBKIT_WEB_VIEW (webview));
		g_debug ("new: settings=%p valid=%d",
			 (void *)s,
			 s ? WEBKIT_IS_SETTINGS (s) : 0);
		if (WEBKIT_IS_SETTINGS (s)) {
			g_debug ("defaults: js=%d js_markup=%d "
				 "plugins=%d webgl=%d "
				 "hyperlink_audit=%d dns_prefetch=%d "
				 "local_storage=%d",
				 webkit_settings_get_enable_javascript (s),
				 webkit_settings_get_enable_javascript_markup (s),
				 webkit_settings_get_enable_plugins (s),
				 webkit_settings_get_enable_webgl (s),
				 webkit_settings_get_enable_hyperlink_auditing (s),
				 webkit_settings_get_enable_dns_prefetching (s),
				 webkit_settings_get_enable_html5_local_storage (s));
		}
	}

	/* F7: Harden WebKit settings.  These calls MUST happen
	 * here in _new(), not in _init(), because GObject's
	 * initialization sequence runs _init() before the
	 * parent WebKitWebView is constructed.  At _init()
	 * time, webkit_web_view_get_settings() returns NULL.
	 * See plan 00016 Phase 6 debug output for proof. */
	{
		WebKitSettings *settings = webkit_web_view_get_settings (
			WEBKIT_WEB_VIEW (webview));

		webkit_settings_set_enable_javascript (settings, FALSE);
		webkit_settings_set_enable_javascript_markup (
			settings, FALSE);
		webkit_settings_set_enable_plugins (settings, FALSE);
		webkit_settings_set_enable_webgl (settings, FALSE);
		webkit_settings_set_enable_hyperlink_auditing (
			settings, FALSE);
		webkit_settings_set_enable_dns_prefetching (
			settings, FALSE);
		webkit_settings_set_enable_html5_local_storage (
			settings, FALSE);

		g_debug ("settings applied: js=%d js_markup=%d "
			 "plugins=%d webgl=%d "
			 "hyperlink_audit=%d dns_prefetch=%d "
			 "local_storage=%d",
			 webkit_settings_get_enable_javascript (settings),
			 webkit_settings_get_enable_javascript_markup (settings),
			 webkit_settings_get_enable_plugins (settings),
			 webkit_settings_get_enable_webgl (settings),
			 webkit_settings_get_enable_hyperlink_auditing (settings),
			 webkit_settings_get_enable_dns_prefetching (settings),
			 webkit_settings_get_enable_html5_local_storage (settings));
	}

		EV_WEB_VIEW(webview)->findcontroller = webkit_web_view_get_find_controller (WEBKIT_WEB_VIEW(webview));
		EV_WEB_VIEW(webview)->findoptions = webkit_find_controller_get_options (EV_WEB_VIEW(webview)->findcontroller);

		EV_WEB_VIEW(webview)->zoom_level = 1.0;

		EV_WEB_VIEW(webview)->findoptions |= WEBKIT_FIND_OPTIONS_NONE;

	return webview;
}

static void
ev_web_view_document_changed_cb (EvDocumentModel *model,
  			         GParamSpec      *pspec,
			         EvWebView       *webview)
{
#if 0 /* FIXME: remove before upstream PR */
	g_print ("[NIGHT-DBG] ev-web-view.c: "
		 "document_changed_cb: "
		 "document=%p, model_inverted=%d, "
		 "inverted_stylesheet=%d\n",
		 (void *)ev_document_model_get_document (model),
		 ev_document_model_get_inverted_colors (model),
		 webview->inverted_stylesheet);
#endif
	g_return_if_fail(EV_IS_WEB_VIEW(webview));
	
	EvDocument *document = ev_document_model_get_document (model);

	if (document != webview->document) {

		if (webview->document )
			g_object_unref(webview->document);

		webview->document = document ;

		if(webview->document) {
			g_object_ref(webview->document);
		}
		webview->inverted_stylesheet = FALSE;

		/*
		 * Apply inverted colors if the model state requires it.
		 * This handles the case where inverted-colors was set
		 * before the document loaded (e.g. restored from metadata
		 * at startup).  The notify::inverted-colors signal fired
		 * when document was still NULL, so EvWebView missed it.
		 * We must apply the night stylesheet here so the page
		 * renders correctly on the first load.
		 */
		if (ev_document_model_get_inverted_colors (model)) {
			ev_document_check_add_night_sheet (webview->document);
			webview->inverted_stylesheet = TRUE;
			ev_document_toggle_night_mode (webview->document, TRUE);
		}

		gint current_page = ev_document_model_get_page(model);

		ev_web_view_change_page (webview, current_page);
		
	}
}       

static void
ev_web_view_inverted_colors_changed_cb (EvDocumentModel *model,
				        GParamSpec      *pspec,
				        EvWebView       *webview)
{
#if 0 /* FIXME: remove before upstream PR */
	{
		EvDocument *dbg_doc =
			ev_document_model_get_document (model);
		g_print ("[NIGHT-DBG] ev-web-view.c: "
			 "inverted_colors_changed_cb: "
			 "inverted=%d, document=%p, "
			 "iswebdoc=%d\n",
			 ev_document_model_get_inverted_colors (model),
			 (void *)dbg_doc,
			 dbg_doc ? dbg_doc->iswebdocument : -1);
	}
#endif
	EvDocument *document = ev_document_model_get_document(model);

	if (!document || !document->iswebdocument)
	    return;

	if (ev_document_model_get_inverted_colors(model) == TRUE) {
		if (document == NULL) {
			ev_document_model_set_inverted_colors(model,FALSE);
			return;
		}
		if (webview->inverted_stylesheet == FALSE) {
			ev_document_check_add_night_sheet(document);
			webview->inverted_stylesheet = TRUE;
		}
		ev_document_toggle_night_mode(document,TRUE);
	}
	else {
		if (document != NULL) {
			ev_document_toggle_night_mode(document,FALSE);
		}
	}

	{
		EvPage *page = ev_document_get_page(document,
		                                    webview->current_page);
		ev_web_view_load_page_content(webview, page);
		g_object_unref(page);
	}
}

/* Callback: model scale changed -> update WebKit zoom.
 * This handles zoom via toolbar dropdown/entry. */
static void
model_scale_changed_cb (EvDocumentModel *model,
                        GParamSpec      *pspec,
                        EvWebView       *webview)
{
	gdouble screen_dpi;
	gdouble new_zoom;

	if (webview->updating_zoom)
		return;

	screen_dpi = ev_document_misc_get_screen_dpi_at_window (
		GTK_WINDOW (gtk_widget_get_toplevel (
			GTK_WIDGET (webview))));

	new_zoom = ev_document_model_get_scale (model)
	           * POINTS_PER_INCH / screen_dpi;

	/* Clamp to valid range */
	if (new_zoom < EV_WEB_VIEW_MIN_ZOOM_LEVEL)
		new_zoom = EV_WEB_VIEW_MIN_ZOOM_LEVEL;
	if (new_zoom > EV_WEB_VIEW_MAX_ZOOM_LEVEL)
		new_zoom = EV_WEB_VIEW_MAX_ZOOM_LEVEL;

	webview->updating_zoom = TRUE;
	webview->zoom_level = new_zoom;
	webkit_web_view_set_zoom_level (
		WEBKIT_WEB_VIEW (webview), new_zoom);
	webview->updating_zoom = FALSE;
}

void
ev_web_view_set_model (EvWebView          *webview,
		       EvDocumentModel    *model)
{
#if 0 /* FIXME: remove before upstream PR */
	g_print ("[NIGHT-DBG] ev-web-view.c: "
		 "set_model: entry, model inverted=%d\n",
		 ev_document_model_get_inverted_colors (model));
#endif
	g_return_if_fail (EV_IS_WEB_VIEW (webview));
	g_return_if_fail (EV_IS_DOCUMENT_MODEL (model));

	if (model == webview->model)
		return;

	if (webview->model) {
		g_signal_handlers_disconnect_by_func (webview->model,
						      ev_web_view_document_changed_cb,
						      webview);
		g_signal_handlers_disconnect_by_func (webview->model,
						      ev_web_view_page_changed_cb,
						      webview);
		g_signal_handlers_disconnect_by_func (webview->model,
						      ev_web_view_inverted_colors_changed_cb,
						      webview);
		g_signal_handlers_disconnect_by_func (webview->model,
						      model_scale_changed_cb,
						      webview);
		g_object_unref (webview->model);
	}
	webview->model = g_object_ref (model);

	/* Initialize webview from model */
	webview->fullscreen = ev_document_model_get_fullscreen (webview->model);
	webview->document = ev_document_model_get_document(webview->model);

	ev_web_view_document_changed_cb (webview->model, NULL, webview);

	g_signal_connect (webview->model, "notify::scale",
			  G_CALLBACK (model_scale_changed_cb),
			  webview);
	g_signal_connect (webview->model, "notify::document",
			  G_CALLBACK (ev_web_view_document_changed_cb),
			  webview);
	g_signal_connect (webview->model, "notify::inverted-colors",
			  G_CALLBACK (ev_web_view_inverted_colors_changed_cb),
			  webview);
	g_signal_connect (webview->model,"page-changed",
			  G_CALLBACK(ev_web_view_page_changed_cb),
			  webview);
}

void
ev_web_view_reload_page (EvWebView         *webview,
                         gint               page)
{
	EvPage *evpage = ev_document_get_page(webview->document, page);
	ev_web_view_load_page_content(webview, evpage);
	g_object_unref(evpage);
}

void
ev_web_view_reload (EvWebView *webview)
{
	web_view_update_range_and_current_page (webview);
}


gboolean
ev_web_view_next_page (EvWebView *webview)
{
	int page, n_pages;

	g_return_val_if_fail (EV_IS_WEB_VIEW (webview), FALSE);
	
	if (!webview->document)
		return FALSE;

	page = ev_document_model_get_page (webview->model);
	n_pages = ev_document_get_n_pages (webview->document);

	page = page + 1;

	if (page < n_pages) {
		ev_document_model_set_page (webview->model, page);
		EvPage *webpage = ev_document_get_page(webview->document,page);
		webview->current_page = page ;
		ev_web_view_load_page_content(webview, webpage);
		g_object_unref(webpage);
		return TRUE;
	} else if (page == n_pages) {
		ev_document_model_set_page (webview->model, page - 1);
		EvPage *webpage = ev_document_get_page(webview->document,page);
		ev_web_view_load_page_content(webview, webpage);
		g_object_unref(webpage);
		return TRUE;
	} else {
		return FALSE;
	}
}

gboolean
ev_web_view_previous_page (EvWebView *webview)
{
	int page;

	g_return_val_if_fail (EV_IS_WEB_VIEW (webview), FALSE);

	if (!webview->document)
		return FALSE;

	page = ev_document_model_get_page (webview->model);

	page = page - 1 ;

	if (page >= 0) {
		ev_document_model_set_page (webview->model, page);
		EvPage *webpage = ev_document_get_page(webview->document,page);
		ev_web_view_load_page_content(webview, webpage);
		g_object_unref(webpage);
		return TRUE;
	} else if (page == -1) {
		ev_document_model_set_page (webview->model, 0);
		EvPage *webpage = ev_document_get_page(webview->document,page);
		ev_web_view_load_page_content(webview, webpage);
		g_object_unref(webpage);
		return TRUE;
	} else {	
		return FALSE;
	}
}
		
/*
 * Callback for webkit_web_view_run_javascript() used by
 * the heading scroll code below.  Re-disables JavaScript
 * after the privileged scrollIntoView() call completes.
 *
 * FIXME: The brief JS-enable window is safe because:
 *  - CSP meta tag has script-src 'none' (blocks content scripts)
 *  - enable_javascript_markup stays FALSE (blocks <script> tags)
 *  - Only the privileged run_javascript() API can execute
 * Remove this FIXME once a non-JS scroll mechanism exists.
 */
static void
on_heading_scroll_finished (GObject      *source,
			    GAsyncResult *result,
			    gpointer      user_data)
{
	WebKitSettings *settings =
		webkit_web_view_get_settings (
			WEBKIT_WEB_VIEW (source));
	webkit_settings_set_enable_javascript (
		settings, FALSE);

	/* Ignore errors (element not found, etc.) */
	webkit_web_view_run_javascript_finish (
		WEBKIT_WEB_VIEW (source), result, NULL);
}

void
ev_web_view_handle_link(EvWebView *webview,EvLink *link)
{
	EvLinkAction *action = NULL;
	EvLinkDest *dest = NULL;
	EvLinkDestType dest_type ;
	action = ev_link_get_action(link);

	if (action == NULL)
		return;

	dest = ev_link_action_get_dest(action);
	
	if (dest == NULL)
		return;

	dest_type = ev_link_dest_get_dest_type(dest);
	
	switch(dest_type) {
		case EV_LINK_DEST_TYPE_PAGE: {
			ev_document_model_set_page(webview->model,ev_link_dest_get_page(dest));
			break;
		}

		case EV_LINK_DEST_TYPE_PAGE_LABEL: {
			const gchar *text = ev_link_dest_get_page_label (dest);
			gint page = atoi(text);

			if (page <= ev_document_get_n_pages(webview->document) && page > 0) {
				ev_document_model_set_page(webview->model,page-1);
			}
			break;
		}
		case EV_LINK_DEST_TYPE_HLINK: {
			const gchar *uri = ev_link_dest_get_named_dest(dest);
			ev_document_model_set_page(webview->model,ev_link_dest_get_page(dest));

			if (uri && uri[0] == '#') {
				/* Fragment-only URI: scroll within the
				 * current page using JavaScript.
				 * webkit_web_view_load_uri() cannot scroll
				 * within HTML loaded via load_html().
				 *
				 * The anchor slug contains only [a-z0-9-]
				 * (generated by generate_slug_from_text()),
				 * so single-quote injection is not possible. */
				const gchar *anchor_id = uri + 1;
				gchar *script = g_strdup_printf (
					"var el = document.getElementById('%s');"
					"if (el) el.scrollIntoView(true);",
					anchor_id);

				WebKitSettings *settings =
					webkit_web_view_get_settings (
						WEBKIT_WEB_VIEW (webview));
				/* FIXME: Temporary JS enable for privileged
				 * scrollIntoView() call.  Safe because CSP
				 * blocks content scripts and JS markup
				 * setting remains disabled. */
				webkit_settings_set_enable_javascript (
					settings, TRUE);

				webkit_web_view_run_javascript (
					WEBKIT_WEB_VIEW (webview), script,
					NULL,
					on_heading_scroll_finished,
					NULL);

				g_free (script);
			} else {
				webkit_web_view_load_uri (
					WEBKIT_WEB_VIEW (webview), uri);
			}
			break;

		default:return;
		}
	}
}
/* Searching */

static void
results_counted_cb(WebKitFindController *findcontroller,
                   guint match_count,
                   EvWebView *webview)
{
	if (match_count > 0 && webview->search->on_result < match_count) {
		webkit_find_controller_search(findcontroller,
			                          webview->search->search_string,
			                          webview->findoptions,
			                          match_count);
		webview->search->search_jump = FALSE;
	}
}

/*
 * Jump to find results once we have changed the page in the webview.
 */
static void
jump_to_find_results(EvWebView *webview,
                     WebKitLoadEvent load_event,
                     gpointer data)
{
	if ( load_event != WEBKIT_LOAD_FINISHED) {
		return;
	}
	if (!webview->search->search_string) {
		return;
	}

	if (webview->search->direction == EV_WEB_VIEW_FIND_NEXT) {
		webview->findoptions &= ~WEBKIT_FIND_OPTIONS_BACKWARDS;
		webview->findoptions &= ~WEBKIT_FIND_OPTIONS_WRAP_AROUND;
	}
	else {
		webview->findoptions |= WEBKIT_FIND_OPTIONS_BACKWARDS;
		webview->findoptions |= WEBKIT_FIND_OPTIONS_WRAP_AROUND;
	}

	webkit_find_controller_count_matches (webview->findcontroller,
	                                      webview->search->search_string,
	                                      webview->findoptions,
	                                      G_MAXUINT);
	webview->search->search_jump = FALSE;
}

static gint
ev_web_view_find_get_n_results (EvWebView *webview, gint page)
{
	return webview->search->results[page];
}

/**
 * jump_to_find_page
 * @webview: #EvWebView instance
 * @direction: Direction to look
 * @shift: Shift from current page
 *
 * Jumps to the first page that has occurences of searched word.
 * Uses a direction where to look and a shift from current page. 
**/
static void
jump_to_find_page (EvWebView *webview, EvWebViewFindDirection direction, gint shift)
{
	int n_pages, i;

	n_pages = ev_document_get_n_pages (webview->document);

	for (i = 0; i < n_pages; i++) {
		int page;

		if (direction == EV_WEB_VIEW_FIND_NEXT)
			page = webview->current_page + i;
		else
			page = webview->current_page - i;		
		page += shift;

		if (page >= n_pages) {
			page = page - n_pages;
		} else if (page < 0) 
			page = page + n_pages;

		if (page == webview->current_page && ev_web_view_find_get_n_results(webview,page) > 0) {
			if (direction == EV_WEB_VIEW_FIND_PREV) {
				webview->findoptions |= WEBKIT_FIND_OPTIONS_WRAP_AROUND;
				webview->findoptions |= WEBKIT_FIND_OPTIONS_BACKWARDS;
			}
			else {
				if (webview->search->search_jump)
					webview->findoptions |= WEBKIT_FIND_OPTIONS_WRAP_AROUND;
				else
					webview->findoptions &= ~WEBKIT_FIND_OPTIONS_WRAP_AROUND;
				
				webview->findoptions &= ~WEBKIT_FIND_OPTIONS_BACKWARDS;
			}

			webkit_find_controller_search (webview->findcontroller,
			                               webview->search->search_string,
			                               webview->findoptions,
			                               /*Highlight all the results.*/
			                               G_MAXUINT);
			webview->search->search_jump = FALSE;
			break;
		}

		if (ev_web_view_find_get_n_results (webview, page) > 0) {
			webview->search->direction = direction;
			webkit_find_controller_search_finish(webview->findcontroller);
			ev_document_model_set_page (webview->model, page);
			break;
		}
	}
}

void
ev_web_view_find_changed (EvWebView *webview, guint *results, gchar *text,gboolean case_sensitive)
{
	webview->search->results = results; 
	webview->search->on_result = 0;
	webview->search->search_string = g_strdup(text);
	webview->search->case_sensitive = case_sensitive;
		if (webview->search->search_jump == TRUE) {
		if (!case_sensitive) {
			webview->findoptions |=	 WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE;
		}
		else {
			webview->findoptions &= ~WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE;
		}
		jump_to_find_page (webview, EV_WEB_VIEW_FIND_NEXT, 0);
	}
}	

void
ev_web_view_find_next (EvWebView *webview)
{
	gint n_results;

	n_results = ev_web_view_find_get_n_results (webview, webview->current_page);
	webview->search->on_result++;

	if (webview->search->on_result >= n_results) {
		webview->search->on_result = 0;
		jump_to_find_page (webview, EV_WEB_VIEW_FIND_NEXT, 1);
	} 
	else {
		webkit_find_controller_search_next(webview->findcontroller);
	}
}

void
ev_web_view_find_previous (EvWebView *webview)
{
	webview->search->on_result--;

	if (webview->search->on_result < 0) {
		jump_to_find_page (webview, EV_WEB_VIEW_FIND_PREV, -1);
		webview->search->on_result = MAX (0, ev_web_view_find_get_n_results (webview, webview->current_page) - 1);
	} else {
		webkit_find_controller_search_previous(webview->findcontroller);
	}
}

void
ev_web_view_find_search_changed (EvWebView *webview)
{
	/* search string has changed, focus on new search result */
	if (webview->search->search_string) {
		g_free(webview->search->search_string);
		webview->search->search_string = NULL;
	}
	webkit_find_controller_search_finish(webview->findcontroller);
	
	webview->search->search_jump = TRUE;
}

void
ev_web_view_find_cancel (EvWebView *webview)
{
	webkit_find_controller_search_finish (webview->findcontroller);
}



void 
ev_web_view_set_handler(EvWebView *webview,gboolean visible)
{
	if (visible) {
		g_signal_connect(webview,
		                 "load-changed",
			             G_CALLBACK(jump_to_find_results),
			             NULL);
			g_signal_connect(webview->findcontroller,
		                 "counted-matches",
		                 G_CALLBACK(results_counted_cb),
		                 webview);
	}
	else {
		g_signal_handlers_disconnect_by_func(webview,
											 jump_to_find_results,
											 NULL);		
		g_signal_handlers_disconnect_by_func(webview,
		                                     results_counted_cb,
		                                     NULL);
	}
}

/* Selection and copying*/
void
ev_web_view_select_all(EvWebView *webview)
{
	webkit_web_view_execute_editing_command(WEBKIT_WEB_VIEW(webview),
	                                        WEBKIT_EDITING_COMMAND_SELECT_ALL);
}

static void
copy_text_cb(WebKitWebView *webview,
             GAsyncResult *res,
             gpointer data)
{
	gboolean okay_to_copy = webkit_web_view_can_execute_editing_command_finish (WEBKIT_WEB_VIEW(webview),
	                                                                            res,
	                                                                            NULL);

	if (okay_to_copy) {
		webkit_web_view_execute_editing_command (WEBKIT_WEB_VIEW(webview),
		                                         WEBKIT_EDITING_COMMAND_COPY);
	}
}

void
ev_web_view_copy(EvWebView *webview)
{
	webkit_web_view_can_execute_editing_command(WEBKIT_WEB_VIEW(webview),
	                                            WEBKIT_EDITING_COMMAND_COPY,
	                                            NULL,
	                                            (GAsyncReadyCallback)copy_text_cb,
	                                            NULL);
}

/*Zoom control*/

/* Sync the current WebKit zoom level back to the
 * EvDocumentModel so the toolbar percentage display
 * reflects the actual zoom. */
static void
ev_web_view_sync_zoom_to_model (EvWebView *webview)
{
	gdouble screen_dpi;

	if (!webview->model)
		return;
	if (webview->updating_zoom)
		return;

	screen_dpi = ev_document_misc_get_screen_dpi_at_window (
		GTK_WINDOW (gtk_widget_get_toplevel (
			GTK_WIDGET (webview))));

	webview->updating_zoom = TRUE;
	ev_document_model_set_scale (webview->model,
		webview->zoom_level * screen_dpi / POINTS_PER_INCH);
	webview->updating_zoom = FALSE;
}

gboolean
ev_web_view_zoom_in (EvWebView *webview)
{
	if (webview->zoom_level >= EV_WEB_VIEW_MAX_ZOOM_LEVEL)
		return FALSE;

	webview->zoom_level += EV_WEB_VIEW_ZOOM_STEP;
	if (webview->zoom_level > EV_WEB_VIEW_MAX_ZOOM_LEVEL)
		webview->zoom_level = EV_WEB_VIEW_MAX_ZOOM_LEVEL;

	webkit_web_view_set_zoom_level (
		WEBKIT_WEB_VIEW (webview), webview->zoom_level);
	ev_web_view_sync_zoom_to_model (webview);
	return TRUE;
}

gboolean
ev_web_view_zoom_out (EvWebView *webview)
{
	if (webview->zoom_level <= EV_WEB_VIEW_MIN_ZOOM_LEVEL)
		return FALSE;

	webview->zoom_level -= EV_WEB_VIEW_ZOOM_STEP;
	if (webview->zoom_level < EV_WEB_VIEW_MIN_ZOOM_LEVEL)
		webview->zoom_level = EV_WEB_VIEW_MIN_ZOOM_LEVEL;

	webkit_web_view_set_zoom_level (
		WEBKIT_WEB_VIEW (webview), webview->zoom_level);
	ev_web_view_sync_zoom_to_model (webview);
	return TRUE;
}

gboolean
ev_web_view_zoom_reset (EvWebView *webview)
{
	if (webview->zoom_level == 1.0)
		return FALSE;

	webview->zoom_level = 1.0;
	webkit_web_view_set_zoom_level (
		WEBKIT_WEB_VIEW (webview), 1.0);
	ev_web_view_sync_zoom_to_model (webview);
	return TRUE;
}

gboolean
ev_web_view_can_zoom_in (EvWebView *webview)
{
	return webview->zoom_level < EV_WEB_VIEW_MAX_ZOOM_LEVEL;
}

gboolean
ev_web_view_can_zoom_out (EvWebView *webview)
{
	return webview->zoom_level > EV_WEB_VIEW_MIN_ZOOM_LEVEL;
}

/**
 * ev_web_view_disconnect_handlers
 * @webview : #EvWebView instance
 * 
 * This function call will disconnect all model signal handlers from the webview, to ensure smooth operation of the Xreader-view.
 * Equivalent to function  ev_view_disconnect_handlers in ev-view.c
 */
void
ev_web_view_disconnect_handlers(EvWebView *webview)
{
	g_signal_handlers_disconnect_by_func(webview->model,
	                                     ev_web_view_document_changed_cb,
	                                     webview);
	g_signal_handlers_disconnect_by_func(webview->model,
	                                     ev_web_view_inverted_colors_changed_cb,
	                                     webview);
	g_signal_handlers_disconnect_by_func(webview->model,
	                                     ev_web_view_page_changed_cb,
	                                     webview);
	g_signal_handlers_disconnect_by_func(webview->model,
	                                     model_scale_changed_cb,
	                                     webview);
}
#endif /* ENABLE_EPUB || ENABLE_MARKDOWN */
