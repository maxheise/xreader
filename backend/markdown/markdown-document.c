/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8; c-indent-level: 8 -*- */
/* this file is part of xreader, a mate document viewer
 *
 *  Copyright (C) 2026 Maximilian Heise
 *
 *  Author:
 *   Maximilian Heise <7600641+maxheise@users.noreply.github.com>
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

#define G_LOG_DOMAIN "XreaderMarkdown"

#include "markdown-document.h"
#include "ev-document-thumbnails.h"
#include "ev-document-find.h"
#include "ev-document-links.h"
#include "ev-document-misc.h"
#include "ev-file-helpers.h"
#include "ev-backends-manager.h"
#include <config.h>

#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <string.h>
#include <stdlib.h>

#include <cmark-gfm.h>
#include <cmark-gfm-core-extensions.h>

/* --- Forward declarations for interface init functions --- */

static void markdown_document_document_thumbnails_iface_init (EvDocumentThumbnailsInterface *iface);
static void markdown_document_document_find_iface_init       (EvDocumentFindInterface       *iface);
static void markdown_document_document_links_iface_init      (EvDocumentLinksInterface       *iface);

/* --- Private struct definition --- */

typedef struct _MarkdownDocumentClass MarkdownDocumentClass;

struct _MarkdownDocumentClass
{
	EvDocumentClass parent_class;
};

struct _MarkdownDocument
{
	EvDocument parent_instance;

	gchar          *uri;
	gchar          *base_dir;
	gchar          *html_fragment;
	gchar          *html_content;
	gchar          *plain_text;
	cmark_node     *ast_root;
	gboolean        night_mode;
	GtkTreeModel   *links_model;
	gboolean        has_headings;
	GHashTable     *anchor_counts;
};

/* --- Type registration --- */

EV_BACKEND_REGISTER_WITH_CODE (MarkdownDocument, markdown_document,
	{
		EV_BACKEND_IMPLEMENT_INTERFACE (EV_TYPE_DOCUMENT_THUMBNAILS,
						markdown_document_document_thumbnails_iface_init);
		EV_BACKEND_IMPLEMENT_INTERFACE (EV_TYPE_DOCUMENT_FIND,
						markdown_document_document_find_iface_init);
		EV_BACKEND_IMPLEMENT_INTERFACE (EV_TYPE_DOCUMENT_LINKS,
						markdown_document_document_links_iface_init);
	} );

/* --- Security Invariants ---
 *
 * The markdown backend relies on multiple defense layers
 * to render untrusted content safely:
 *
 * 1. cmark-gfm SAFE mode (CMARK_OPT_SAFE) is the primary
 *    defense against HTML injection.  It suppresses raw
 *    HTML blocks and dangerous URIs in the markdown AST.
 *
 * 2. cmark-gfm tagfilter extension strips residual
 *    dangerous HTML tags as a backup layer.
 *
 * 3. JavaScript is disabled in the WebKit settings
 *    (ev-web-view.c), preventing script execution even
 *    if injection bypasses layers 1-2.
 *
 * 4. Content Security Policy meta tag (F4) restricts
 *    subresource origins: only file: and data: for
 *    images/fonts/media, 'unsafe-inline' for embedded
 *    CSS, and 'none' for scripts/objects/connections.
 *
 * 5. resource-load-started handler (F1 in ev-web-view.c)
 *    blocks remote subresource loads at the WebKit layer,
 *    providing defense-in-depth behind CSP.
 *
 * 6. Ephemeral WebKit context (F6 in ev-web-view.c)
 *    prevents cookies, caches, and local storage from
 *    persisting across sessions.
 *
 * 7. WebKit process sandbox (F10 in ev-web-view.c)
 *    provides OS-level isolation for the rendering
 *    subprocess.
 *
 * cmark-gfm version note (F3):
 *   The current dependency has no version floor.  The
 *   security-recommended minimum is 0.29.0.gfm.10
 *   which includes fixes for CVE-2022-24724 and
 *   CVE-2023-24824 (heap corruption).  Patching
 *   cmark-gfm to a safe version is the responsibility
 *   of the Linux distribution's package maintainers,
 *   not this project.
 *
 * File size limit note (F8):
 *   MD_MAX_FILE_SIZE is 256 MiB, which is generous for
 *   an interactive viewer.  The security assessment
 *   recommended 10-50 MiB, but 256 MiB was kept per
 *   project decision to avoid rejecting legitimate
 *   large documents.
 *
 * SVG data URI note (V6):
 *   cmark-gfm SAFE mode blocks data:image/svg+xml in
 *   image tags.  This is an implicit dependency on
 *   cmark-gfm behavior; if a future version relaxes
 *   this filtering, SVG-based XSS could re-emerge.
 */

/* --- Named Constants --- */

/* Thumbnail reference dimensions in pixels, matching the
 * web document defaults in ev-document.c */
#define MD_THUMB_PAGE_WIDTH   800.0
#define MD_THUMB_PAGE_HEIGHT  1080.0

/* Text margin in thumbnail rendering (pixels) */
#define MD_THUMB_PADDING      4

/* Font description for thumbnail text preview */
#define MD_THUMB_FONT_DESC    "Sans 2"

/* Night mode background color for thumbnails.
 * Derived from CSS --body-bg: #1a1a2e
 * R: 0x1a/0xff = 0.102, G: 0x1a/0xff = 0.102,
 * B: 0x2e/0xff = 0.180 */
#define MD_THUMB_BG_NIGHT_R   0.1
#define MD_THUMB_BG_NIGHT_G   0.1
#define MD_THUMB_BG_NIGHT_B   0.18

/* Day mode text color for thumbnails.
 * Derived from CSS --body-text: #24292e
 * R: 0x24/0xff = 0.141, G: 0x29/0xff = 0.161,
 * B: 0x2e/0xff = 0.180 */
#define MD_THUMB_TEXT_DAY_R   0.14
#define MD_THUMB_TEXT_DAY_G   0.16
#define MD_THUMB_TEXT_DAY_B   0.18

/* Night mode text color for thumbnails.
 * Derived from CSS --body-text: #e0e0e0
 * R,G,B: 0xe0/0xff = 0.878 */
#define MD_THUMB_TEXT_NIGHT_R 0.88
#define MD_THUMB_TEXT_NIGHT_G 0.88
#define MD_THUMB_TEXT_NIGHT_B 0.88

/* Fallback body max-width if GSettings unavailable */
#define MD_DEFAULT_MAX_WIDTH  "none"

/* Maximum markdown file size (256 MiB) to prevent
 * memory exhaustion from pathologically large files */
#define MD_MAX_FILE_SIZE      (256 * 1024 * 1024)

/* --- CSS Stylesheets --- */

/* CSS color schemes for day and night mode rendering.
 *
 * Day mode colors are derived from GitHub's Primer CSS,
 * the default stylesheet used for markdown rendering on
 * github.com.  This provides a familiar, well-tested
 * reading experience.
 *
 * Night mode uses a dark blue-tinted palette (#1a1a2e
 * background) rather than pure black, which reduces eye
 * strain and provides better contrast with colored syntax
 * elements.  The blue tint is intentional: pure black
 * backgrounds on LCD displays appear harsh and cause more
 * halation than dark blue-gray. */

/* CSS custom properties for day mode colors.
 * Source: GitHub Primer CSS (primer.style) */
static const char *CSS_COLORS_DAY =
	":root {"
	"  --body-text: #24292e;"
	"  --body-bg: #ffffff;"
	"  --heading-color: inherit;"
	"  --code-bg: #f6f8fa;"
	"  --heading-border: #eaecef;"
	"  --table-border: #dfe2e5;"
	"  --th-bg: #f6f8fa;"
	"  --blockquote-text: #6a737d;"
	"  --blockquote-border: #dfe2e5;"
	"  --link-color: #0366d6;"
	"  --hr-color: #e1e4e8;"
	"}";

/* CSS custom properties for night mode colors.
 * Dark blue-tinted palette for reduced eye strain. */
static const char *CSS_COLORS_NIGHT =
	":root {"
	"  --body-text: #e0e0e0;"
	"  --body-bg: #1a1a2e;"
	"  --heading-color: #f0f0f0;"
	"  --code-bg: #2a2a4a;"
	"  --heading-border: #3a3a5e;"
	"  --table-border: #3a3a5e;"
	"  --th-bg: #2a2a4a;"
	"  --blockquote-text: #a0a0b0;"
	"  --blockquote-border: #3a3a5e;"
	"  --link-color: #6699cc;"
	"  --hr-color: #3a3a5e;"
	"}";

/* Structural and layout rules using CSS custom properties for colors */
static const char *CSS_LAYOUT =
	"body {"
	"  font-family: -webkit-system-font, sans-serif;"
	"  font-size: 16px;"
	"  line-height: 1.6;"
	"  color: var(--body-text);"
	"  background-color: var(--body-bg);"
	"  margin: 0 auto;"
	"  padding: 1em 2em;"
	"}"
	"h1, h2, h3, h4, h5, h6 {"
	"  margin-top: 1.5em;"
	"  margin-bottom: 0.5em;"
	"  font-weight: 600;"
	"  line-height: 1.25;"
	"  color: var(--heading-color);"
	"}"
	"h1 { font-size: 2em; border-bottom: 1px solid var(--heading-border);"
	"     padding-bottom: 0.3em; }"
	"h2 { font-size: 1.5em; border-bottom: 1px solid var(--heading-border);"
	"     padding-bottom: 0.3em; }"
	"h3 { font-size: 1.25em; }"
	"code {"
	"  font-family: monospace;"
	"  font-size: 0.9em;"
	"  background-color: var(--code-bg);"
	"  padding: 0.2em 0.4em;"
	"  border-radius: 3px;"
	"}"
	"pre {"
	"  background-color: var(--code-bg);"
	"  padding: 1em;"
	"  overflow-x: auto;"
	"  border-radius: 6px;"
	"  line-height: 1.45;"
	"}"
	"pre code {"
	"  background-color: transparent;"
	"  padding: 0;"
	"}"
	"table {"
	"  border-collapse: collapse;"
	"  width: 100%;"
	"  margin: 1em 0;"
	"}"
	"th, td {"
	"  border: 1px solid var(--table-border);"
	"  padding: 0.5em 1em;"
	"  text-align: left;"
	"}"
	"th { background-color: var(--th-bg); font-weight: 600; }"
	"blockquote {"
	"  margin: 1em 0;"
	"  padding: 0 1em;"
	"  color: var(--blockquote-text);"
	"  border-left: 0.25em solid var(--blockquote-border);"
	"}"
	"img { max-width: 100%; height: auto; }"
	"a { color: var(--link-color); text-decoration: none; }"
	"a:hover { text-decoration: underline; }"
	"hr {"
	"  height: 0.25em;"
	"  background-color: var(--hr-color);"
	"  border: 0;"
	"  margin: 1.5em 0;"
	"}"
	"del { text-decoration: line-through; }"
	"ul.task-list { list-style: none; padding-left: 1em; }"
	"li.task-list-item input[type=checkbox] {"
	"  margin-right: 0.5em;"
	"  pointer-events: none;"
	"  cursor: default;"
	"}";

/* --- HTML Document Builder --- */

static gchar *
markdown_build_html_document (const char *html_fragment,
                              gboolean    night_mode)
{
	const char *colors = night_mode ? CSS_COLORS_NIGHT
	                               : CSS_COLORS_DAY;

	/* GLib convention: g_settings_new() aborts if the
	 * schema is missing (programming error).  The NULL
	 * guard is defensive hardening that also documents
	 * the fallback default. */
	GSettings *settings = g_settings_new (
		"org.x.reader.backends.markdown");
	gchar *max_width;
	if (settings) {
		max_width = g_settings_get_string (
			settings, "body-max-width");
		g_object_unref (settings);
	} else {
		max_width = g_strdup (MD_DEFAULT_MAX_WIDTH);
	}

	gchar *html = g_strdup_printf (
		"<!DOCTYPE html>\n"
		"<html>\n"
		"<head>\n"
		"<meta charset=\"UTF-8\">\n"
		"<meta name=\"viewport\" "
		"content=\"width=device-width, "
		"initial-scale=1\">\n"
		/* F4: Content Security Policy restricts
		 * subresource origins.  style-src
		 * 'unsafe-inline' is required because CSS
		 * is embedded via <style> tags.  script-src
		 * 'none' blocks all scripts even if
		 * JavaScript were somehow re-enabled. */
		"<meta http-equiv=\"Content-Security-Policy\" "
		"content=\""
		"default-src 'none'; "
		"img-src file: data:; "
		"style-src 'unsafe-inline'; "
		"font-src file: data:; "
		"media-src file: data:; "
		"script-src 'none'; "
		"object-src 'none'; "
		"connect-src 'none';"
		"\">\n"
		"<style>\n%s\n%s\n"
		"body { max-width: %s; }\n"
		"</style>\n"
		"</head>\n"
		"<body>\n%s\n</body>\n"
		"</html>\n",
		colors,
		CSS_LAYOUT,
		max_width,
		html_fragment);

	g_free (max_width);

	g_debug ("CSP meta tag injected");
	g_debug ("html document built: fragment_len=%zu night_mode=%d",
		 strlen (html_fragment), night_mode);
	return html;
}

/* --- Encoding Detection and Conversion --- */

static gchar *
try_convert (const gchar  *data,
             gsize         len,
             const gchar  *from_encoding,
             gsize        *out_len,
             GError      **error)
{
	GError *conv_error = NULL;
	gchar *utf8 = g_convert (data, len,
	                         "UTF-8", from_encoding,
	                         NULL, out_len, &conv_error);
	if (utf8) {
		g_info ("Markdown file converted from %s to "
		        "UTF-8", from_encoding);
		return utf8;
	}
	g_error_free (conv_error);
	return NULL;
}

static const gchar *
detect_bomless_utf16 (const gchar *raw, gsize len)
{
	if (len < 8)
		return NULL;

	gboolean le = TRUE, be = TRUE;
	gsize check = (len < 32) ? len : 32;

	/* Round down to an even number so the loop only
	 * inspects complete 2-byte pairs */
	check &= ~(gsize)1;

	for (gsize i = 0; i < check; i += 2) {
		if ((guint8) raw[i + 1] != 0x00)
			le = FALSE;
		if ((guint8) raw[i] != 0x00)
			be = FALSE;
	}

	if (le) return "UTF-16LE";
	if (be) return "UTF-16BE";
	return NULL;
}

static gchar *
normalize_to_utf8 (const gchar *raw,
                   gsize        raw_len,
                   gsize       *out_len,
                   GError     **error)
{
	const guint8 *b = (const guint8 *) raw;

	/* UTF-32 BE BOM: 00 00 FE FF */
	if (raw_len >= 4 &&
	    b[0] == 0x00 && b[1] == 0x00 &&
	    b[2] == 0xFE && b[3] == 0xFF) {
		g_info ("Detected UTF-32BE BOM");
		return try_convert (raw + 4, raw_len - 4,
		                    "UTF-32BE", out_len, error);
	}

	/* UTF-32 LE BOM: FF FE 00 00 (check before UTF-16 LE) */
	if (raw_len >= 4 &&
	    b[0] == 0xFF && b[1] == 0xFE &&
	    b[2] == 0x00 && b[3] == 0x00) {
		g_info ("Detected UTF-32LE BOM");
		return try_convert (raw + 4, raw_len - 4,
		                    "UTF-32LE", out_len, error);
	}

	/* UTF-8 BOM: EF BB BF */
	if (raw_len >= 3 &&
	    b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
		gsize utf8_len = raw_len - 3;
		if (g_utf8_validate (raw + 3, utf8_len, NULL)) {
			g_info ("Detected UTF-8 BOM");
			*out_len = utf8_len;
			return g_memdup2 (raw + 3, utf8_len);
		}
		g_set_error (error, EV_DOCUMENT_ERROR,
		             EV_DOCUMENT_ERROR_INVALID,
		             "File has UTF-8 BOM but contains "
		             "invalid UTF-8 sequences");
		return NULL;
	}

	/* UTF-16 BE BOM: FE FF */
	if (raw_len >= 2 &&
	    b[0] == 0xFE && b[1] == 0xFF) {
		g_info ("Detected UTF-16BE BOM");
		return try_convert (raw + 2, raw_len - 2,
		                    "UTF-16BE", out_len, error);
	}

	/* UTF-16 LE BOM: FF FE */
	if (raw_len >= 2 &&
	    b[0] == 0xFF && b[1] == 0xFE) {
		g_info ("Detected UTF-16LE BOM");
		return try_convert (raw + 2, raw_len - 2,
		                    "UTF-16LE", out_len, error);
	}

	/* No BOM: try UTF-8 (ASCII is a subset) */
	if (g_utf8_validate (raw, raw_len, NULL)) {
		*out_len = raw_len;
		return g_memdup2 (raw, raw_len);
	}

	/* BOM-less UTF-16 heuristic */
	const gchar *utf16_guess =
		detect_bomless_utf16 (raw, raw_len);
	if (utf16_guess) {
		gchar *utf8 = try_convert (raw, raw_len,
		                           utf16_guess, out_len,
		                           error);
		if (utf8) return utf8;
	}

	/* System locale encoding (if not UTF-8) */
	const gchar *locale_charset;
	if (!g_get_charset (&locale_charset)) {
		gchar *utf8 = try_convert (raw, raw_len,
		                           locale_charset, out_len,
		                           error);
		if (utf8) return utf8;
	}

	/* Final fallback: Windows-1252 (always succeeds) */
	gchar *utf8 = try_convert (raw, raw_len,
	                           "WINDOWS-1252", out_len,
	                           error);
	if (utf8) return utf8;

	g_set_error (error, EV_DOCUMENT_ERROR,
	             EV_DOCUMENT_ERROR_INVALID,
	             "Unable to determine file encoding");
	return NULL;
}

/* --- Slug Generation for Heading Anchors --- */

static gchar *
heading_to_slug (const gchar *text)
{
	gchar *lower = g_utf8_strdown (text, -1);
	GString *slug = g_string_new (NULL);
	const gchar *p = lower;

	while (*p) {
		gunichar ch = g_utf8_get_char (p);
		if (g_unichar_isalnum (ch)) {
			gchar buf[6];
			gint len = g_unichar_to_utf8 (
				g_unichar_tolower (ch), buf);
			g_string_append_len (slug, buf, len);
		} else if (ch == ' ' || ch == '-' ||
		           ch == '_') {
			if (slug->len > 0 &&
			    slug->str[slug->len - 1] != '-')
				g_string_append_c (slug, '-');
		}
		p = g_utf8_next_char (p);
	}

	/* Strip trailing hyphens */
	while (slug->len > 0 &&
	       slug->str[slug->len - 1] == '-')
		g_string_truncate (slug, slug->len - 1);

	g_free (lower);
	return g_string_free (slug, FALSE);
}

/* Thread-safe lazy initialization of the tag-stripping
 * regex.  The compiled GRegex is immutable after creation
 * and persists for the process lifetime.  Matches the
 * G_ONCE_INIT pattern used in ev-job-scheduler.c. */
static GRegex *
get_strip_tags_regex (void)
{
	static GRegex *re = NULL;
	if (g_once_init_enter (&re)) {
		GRegex *compiled = g_regex_new (
			"<[^>]*>", 0, 0, NULL);
		g_once_init_leave (&re, compiled);
	}
	return re;
}

/* Strip HTML tags from a string for slug generation.
 * Always returns a non-NULL, g_free()-able string. */
static gchar *
strip_html_tags (const gchar *html)
{
	GRegex *re;
	gchar *result;

	re = get_strip_tags_regex ();
	if (!re)
		return g_strdup (html);

	result = g_regex_replace_literal (re, html, -1, 0,
	                                  "", 0, NULL);

	return result ? result : g_strdup (html);
}

/* Generate a deduplicated slug using the anchor_counts
 * hash table. First occurrence: "slug", second: "slug-1",
 * third: "slug-2", etc. */
static gchar *
make_unique_slug (GHashTable  *anchor_counts,
                  const gchar *text)
{
	gchar *stripped = strip_html_tags (text);
	gchar *base_slug = heading_to_slug (stripped);
	g_free (stripped);

	gpointer val = g_hash_table_lookup (anchor_counts,
	                                    base_slug);
	gint count = GPOINTER_TO_INT (val);

	gchar *slug;
	if (count == 0) {
		slug = g_strdup (base_slug);
	} else {
		slug = g_strdup_printf ("%s-%d", base_slug,
		                        count);
	}

	g_hash_table_insert (anchor_counts,
	                     g_strdup (base_slug),
	                     GINT_TO_POINTER (count + 1));
	g_free (base_slug);
	return slug;
}

/* --- Anchor ID Injection into HTML --- */

/* GRegexEvalCallback for injecting id attributes into
 * heading tags. The user_data is a GHashTable for
 * deduplication counting. */
static gboolean
inject_anchor_cb (const GMatchInfo *match_info,
                  GString          *result,
                  gpointer          user_data)
{
	GHashTable *anchor_counts = (GHashTable *) user_data;
	gchar *level = g_match_info_fetch (match_info, 1);
	gchar *content = g_match_info_fetch (match_info, 2);
	gchar *slug = make_unique_slug (anchor_counts,
	                                content);

	/* F5: Escape the slug before embedding in the
	 * id attribute to prevent HTML injection through
	 * crafted heading text. */
	gchar *escaped_slug = g_markup_escape_text (slug, -1);
	g_debug ("slug escaped: raw=%s escaped=%s", slug, escaped_slug);

	g_string_append_printf (result,
		"<h%s id=\"%s\">%s</h%s>",
		level, escaped_slug, content, level);

	g_free (escaped_slug);
	g_free (slug);
	g_free (content);
	g_free (level);
	return FALSE;
}

/* Thread-safe lazy initialization of the heading anchor
 * regex.  Same pattern as get_strip_tags_regex(). */
static GRegex *
get_heading_regex (void)
{
	static GRegex *re = NULL;
	if (g_once_init_enter (&re)) {
		GRegex *compiled = g_regex_new (
			"<h([1-6])>(.*?)</h\\1>",
			G_REGEX_DOTALL, 0, NULL);
		g_once_init_leave (&re, compiled);
	}
	return re;
}

/* Inject id= attributes into heading tags for TOC anchors.
 * Always returns a non-NULL, g_free()-able string. */
static gchar *
inject_heading_anchors (const gchar *html,
                        GHashTable  *anchor_counts)
{
	GRegex *re;
	gchar *result;

	g_hash_table_remove_all (anchor_counts);

	re = get_heading_regex ();
	if (!re)
		return g_strdup (html);

	result = g_regex_replace_eval (re, html, -1, 0, 0,
	                               inject_anchor_cb,
	                               anchor_counts, NULL);

	return result ? result : g_strdup (html);
}

/* --- GSettings: cmark rendering options --- */

static gint
get_cmark_options (void)
{
	GSettings *settings = g_settings_new (
		"org.x.reader.backends.markdown");
	gint opts = CMARK_OPT_VALIDATE_UTF8;

	/* Defensive: g_settings_new() aborts on missing
	 * schema per GLib convention.  If it somehow
	 * returns NULL, fall back to safe defaults. */
	if (!settings)
		return opts;

	if (g_settings_get_boolean (settings, "hard-breaks"))
		opts |= CMARK_OPT_HARDBREAKS;
	if (g_settings_get_boolean (settings,
	                            "smart-typography"))
		opts |= CMARK_OPT_SMART;
	if (g_settings_get_boolean (settings, "footnotes"))
		opts |= CMARK_OPT_FOOTNOTES;
	if (g_settings_get_boolean (settings,
	                            "strikethrough-double-tilde"))
		opts |= CMARK_OPT_STRIKETHROUGH_DOUBLE_TILDE;
	if (g_settings_get_boolean (settings,
	                            "table-css-style"))
		opts |= CMARK_OPT_TABLE_PREFER_STYLE_ATTRIBUTES;
	if (g_settings_get_boolean (settings,
	                            "github-pre-lang"))
		opts |= CMARK_OPT_GITHUB_PRE_LANG;

	g_object_unref (settings);
	/* NEVER set CMARK_OPT_UNSAFE */
	g_debug ("cmark opts=0x%x (VALIDATE_UTF8%s%s%s%s%s%s, no UNSAFE)",
		 opts,
		 (opts & CMARK_OPT_HARDBREAKS) ? " HARDBREAKS" : "",
		 (opts & CMARK_OPT_SMART) ? " SMART" : "",
		 (opts & CMARK_OPT_FOOTNOTES) ? " FOOTNOTES" : "",
		 (opts & CMARK_OPT_STRIKETHROUGH_DOUBLE_TILDE) ? " STRIKETHROUGH_DOUBLE_TILDE" : "",
		 (opts & CMARK_OPT_TABLE_PREFER_STYLE_ATTRIBUTES) ? " TABLE_STYLE" : "",
		 (opts & CMARK_OPT_GITHUB_PRE_LANG) ? " GITHUB_PRE_LANG" : "");
	return opts;
}

/* --- Null byte replacement (GFM Sec 2.3) --- */

/* Replace U+0000 with U+FFFD in a buffer. Returns a
 * new buffer if NULLs were found (caller must free old),
 * or returns the same pointer if no NULLs. */
static gchar *
replace_null_bytes (gchar *data,
                    gsize *length)
{
	gsize null_count = 0;
	gsize len = *length;

	for (gsize i = 0; i < len; i++) {
		if (data[i] == '\0')
			null_count++;
	}

	if (null_count == 0)
		return data;

	/* Each NULL (1 byte) becomes U+FFFD (3 bytes UTF-8):
	 * net +2 per NULL */
	gsize new_len = len + (null_count * 2);
	gchar *cleaned = g_malloc (new_len);
	gsize j = 0;

	for (gsize i = 0; i < len; i++) {
		if (data[i] == '\0') {
			cleaned[j++] = (gchar) 0xEF;
			cleaned[j++] = (gchar) 0xBF;
			cleaned[j++] = (gchar) 0xBD;
		} else {
			cleaned[j++] = data[i];
		}
	}

	g_debug ("null bytes replaced: %zu found in %zu bytes",
		 null_count, len);
	*length = new_len;
	return cleaned;
}

/* --- TOC Building from cmark AST --- */

/* Extract plain text from a heading node by walking
 * its inline children. */
static gchar *
cmark_heading_get_text (cmark_node *heading)
{
	GString *text = g_string_new (NULL);
	cmark_iter *iter = cmark_iter_new (heading);
	cmark_event_type ev;

	while ((ev = cmark_iter_next (iter)) != CMARK_EVENT_DONE) {
		cmark_node *node = cmark_iter_get_node (iter);
		if (ev == CMARK_EVENT_ENTER &&
		    cmark_node_get_type (node) == CMARK_NODE_TEXT) {
			const char *literal =
				cmark_node_get_literal (node);
			if (literal)
				g_string_append (text, literal);
		}
		if (ev == CMARK_EVENT_ENTER &&
		    cmark_node_get_type (node) == CMARK_NODE_CODE) {
			const char *literal =
				cmark_node_get_literal (node);
			if (literal)
				g_string_append (text, literal);
		}
		if (ev == CMARK_EVENT_ENTER &&
		    cmark_node_get_type (node) == CMARK_NODE_SOFTBREAK) {
			g_string_append_c (text, ' ');
		}
	}

	cmark_iter_free (iter);
	return g_string_free (text, FALSE);
}

/* Stack entry for the heading hierarchy algorithm */
typedef struct {
	gint level;
	GtkTreeIter iter;
} HeadingStackEntry;

static GtkTreeModel *
build_links_model (cmark_node *ast_root,
                   GHashTable *anchor_counts)
{
	GtkTreeStore *store;
	cmark_iter *iter;
	cmark_event_type ev;
	GArray *stack;

	store = gtk_tree_store_new (EV_DOCUMENT_LINKS_COLUMN_NUM_COLUMNS,
	                            G_TYPE_STRING,
	                            G_TYPE_OBJECT,
	                            G_TYPE_BOOLEAN,
	                            G_TYPE_STRING);

	stack = g_array_new (FALSE, FALSE,
	                     sizeof (HeadingStackEntry));

	g_hash_table_remove_all (anchor_counts);

	iter = cmark_iter_new (ast_root);
	while ((ev = cmark_iter_next (iter)) != CMARK_EVENT_DONE) {
		cmark_node *node = cmark_iter_get_node (iter);

		if (ev != CMARK_EVENT_ENTER)
			continue;
		if (cmark_node_get_type (node) != CMARK_NODE_HEADING)
			continue;

		gint level = cmark_node_get_heading_level (node);
		gchar *heading_text = cmark_heading_get_text (node);
		gchar *slug = make_unique_slug (anchor_counts,
		                                heading_text);

		/* Stack-based hierarchy: pop entries with
		 * level >= current */
		while (stack->len > 0) {
			HeadingStackEntry *top =
				&g_array_index (stack,
				                HeadingStackEntry,
				                stack->len - 1);
			if (top->level >= level)
				g_array_remove_index (stack,
				                      stack->len - 1);
			else
				break;
		}

		/* Determine parent */
		GtkTreeIter *parent = NULL;
		if (stack->len > 0) {
			HeadingStackEntry *top =
				&g_array_index (stack,
				                HeadingStackEntry,
				                stack->len - 1);
			parent = &top->iter;
		}

		/* Build HLINK destination with fragment URI */
		gchar *fragment_uri = g_strdup_printf ("#%s",
		                                       slug);
		EvLinkDest *dest =
			ev_link_dest_new_hlink (fragment_uri, 0);
		EvLinkAction *action =
			ev_link_action_new_dest (dest);
		EvLink *link = ev_link_new (heading_text,
		                            action);

		/* Append to tree store */
		HeadingStackEntry entry;
		entry.level = level;
		gtk_tree_store_append (store, &entry.iter,
		                       parent);
		gtk_tree_store_set (store, &entry.iter,
			EV_DOCUMENT_LINKS_COLUMN_MARKUP,
			heading_text,
			EV_DOCUMENT_LINKS_COLUMN_LINK, link,
			EV_DOCUMENT_LINKS_COLUMN_EXPAND, FALSE,
			-1);

		g_array_append_val (stack, entry);

		g_object_unref (link);
		g_free (fragment_uri);
		g_free (slug);
		g_free (heading_text);
	}

	cmark_iter_free (iter);
	g_array_free (stack, TRUE);

	return GTK_TREE_MODEL (store);
}

/* Check whether AST contains any heading nodes */
static gboolean
ast_has_headings (cmark_node *ast_root)
{
	cmark_iter *iter;
	cmark_event_type ev;
	gboolean found = FALSE;

	iter = cmark_iter_new (ast_root);
	while ((ev = cmark_iter_next (iter)) != CMARK_EVENT_DONE) {
		cmark_node *node = cmark_iter_get_node (iter);
		if (ev == CMARK_EVENT_ENTER &&
		    cmark_node_get_type (node) == CMARK_NODE_HEADING) {
			found = TRUE;
			break;
		}
	}
	cmark_iter_free (iter);
	return found;
}

/* Forward declaration: defined in GObject Lifecycle section
 * below, but needed by markdown_store_results(). */
static void markdown_document_clear (MarkdownDocument *md);

/* --- Load Helpers --- */

/*
 * markdown_read_file:
 * @uri:          document URI (file:// scheme)
 * @out_text:     (out): UTF-8 text, g_free()-able
 * @out_len:      (out): byte length of @out_text
 * @out_filename: (out): local filename, g_free()-able
 * @error:        return location for a GError
 *
 * Converts @uri to a local path, validates file size,
 * reads the file, detects encoding, converts to UTF-8,
 * and replaces null bytes per GFM Sec 2.3.
 *
 * Returns: TRUE on success, FALSE on failure with
 *          @error set.
 */
static gboolean
markdown_read_file (const char  *uri,
                    gchar      **out_text,
                    gsize       *out_len,
                    gchar      **out_filename,
                    GError     **error)
{
	gchar *filename = NULL;
	gchar *raw_contents = NULL;
	gsize raw_length = 0;
	gchar *md_text = NULL;
	gsize md_len = 0;

	/* Step 1: Convert URI to local filename */
	filename = g_filename_from_uri (uri, NULL, error);
	if (!filename)
		return FALSE;

	/* Step 1.5: Reject files larger than MD_MAX_FILE_SIZE
	 * to prevent memory exhaustion.  g_stat() is GLib's
	 * portable stat wrapper (handles Windows/POSIX). */
	{
		GStatBuf st;
		if (g_stat (filename, &st) == 0) {
			g_debug ("file size check: %" G_GINT64_FORMAT " bytes (limit %d)",
				 (gint64) st.st_size, MD_MAX_FILE_SIZE);
			if (st.st_size > MD_MAX_FILE_SIZE) {
				g_warning ("file rejected: size %" G_GINT64_FORMAT " exceeds limit %d",
					   (gint64) st.st_size, MD_MAX_FILE_SIZE);
				g_set_error (error, EV_DOCUMENT_ERROR,
				             EV_DOCUMENT_ERROR_INVALID,
				             "Markdown file exceeds "
				             "maximum size (%d MiB)",
				             MD_MAX_FILE_SIZE / (1024 * 1024));
				g_free (filename);
				return FALSE;
			}
		}
	}

	/* Step 2: Read entire file into memory */
	if (!g_file_get_contents (filename, &raw_contents,
	                          &raw_length, error)) {
		g_free (filename);
		return FALSE;
	}

	/* Defense-in-depth: check size after read too, as
	 * g_file_get_contents() length may differ from stat
	 * for special files or race conditions */
	if (raw_length > (gsize) MD_MAX_FILE_SIZE) {
		g_warning ("file rejected: size %" G_GINT64_FORMAT " exceeds limit %d",
			   (gint64) raw_length, MD_MAX_FILE_SIZE);
		g_set_error (error, EV_DOCUMENT_ERROR,
		             EV_DOCUMENT_ERROR_INVALID,
		             "Markdown file exceeds "
		             "maximum size (%d MiB)",
		             MD_MAX_FILE_SIZE / (1024 * 1024));
		g_free (raw_contents);
		g_free (filename);
		return FALSE;
	}

	/* Step 3: Detect encoding and convert to UTF-8 */
	md_text = normalize_to_utf8 (raw_contents, raw_length,
	                             &md_len, error);
	g_free (raw_contents);
	if (!md_text) {
		g_free (filename);
		return FALSE;
	}

	/* Step 3.5: Replace U+0000 with U+FFFD
	 * (GFM Sec 2.3, RFC 7763) */
	{
		gchar *cleaned = replace_null_bytes (md_text,
		                                     &md_len);
		if (cleaned != md_text) {
			g_free (md_text);
			md_text = cleaned;
		}
	}

	*out_text = md_text;
	*out_len = md_len;
	*out_filename = filename;
	return TRUE;
}

/*
 * markdown_parse_and_render:
 * @md_text:   UTF-8 markdown source
 * @md_len:    byte length of @md_text
 * @out_ast:   (out): cmark AST root node
 * @out_html:  (out): HTML string (malloc'd by cmark,
 *             caller must free() with libc free())
 * @out_plain: (out): plain text string (malloc'd by
 *             cmark, caller must free() with libc free())
 * @error:     return location for a GError
 *
 * Registers GFM extensions, reads cmark options from
 * GSettings, parses the markdown text, and renders
 * the AST to both HTML and plain text.
 *
 * Returns: TRUE on success, FALSE on failure with
 *          @error set.
 */
static gboolean
markdown_parse_and_render (const gchar  *md_text,
                           gsize         md_len,
                           cmark_node  **out_ast,
                           char        **out_html,
                           char        **out_plain,
                           GError      **error)
{
	cmark_parser *parser = NULL;
	cmark_node *ast = NULL;
	cmark_llist *extensions = NULL;
	gint opts;

	/* Step 4: Register GFM extensions (once per process) */
	cmark_gfm_core_extensions_ensure_registered ();

	/* Step 5: Read rendering options from GSettings */
	opts = get_cmark_options ();

	/* Step 6: Create parser and attach GFM extensions */
	parser = cmark_parser_new (opts);
	if (!parser) {
		g_set_error (error, EV_DOCUMENT_ERROR,
		             EV_DOCUMENT_ERROR_INVALID,
		             "Failed to create markdown parser");
		return FALSE;
	}

	{
		static const char *ext_names[] = {
			"table", "strikethrough", "autolink",
			"tagfilter", "tasklist", NULL
		};
		for (int i = 0; ext_names[i] != NULL; i++) {
			cmark_syntax_extension *ext;
			ext = cmark_find_syntax_extension (
				ext_names[i]);
			if (ext) {
				cmark_parser_attach_syntax_extension (
					parser, ext);
			}
		}
	}
	g_debug ("extensions: table strikethrough autolink tagfilter tasklist");

	/* Step 7: Feed markdown text and finish parsing */
	cmark_parser_feed (parser, md_text, md_len);
	ast = cmark_parser_finish (parser);
	if (!ast) {
		g_set_error (error, EV_DOCUMENT_ERROR,
		             EV_DOCUMENT_ERROR_INVALID,
		             "Failed to parse markdown");
		cmark_parser_free (parser);
		return FALSE;
	}

	g_debug ("cmark parse complete: input %zu bytes", md_len);

	/* Get extensions list for render calls */
	extensions = cmark_parser_get_syntax_extensions (
		parser);

	/* Step 8: Render AST to HTML fragment.
	 * cmark returns malloc'd strings: use free(),
	 * not g_free(). Safe mode is the default (strips
	 * <script>, <iframe>, etc.). */
	*out_html = cmark_render_html (ast, opts, extensions);
	g_debug ("html rendered: %zu bytes",
		 *out_html ? strlen (*out_html) : 0);

	/* Step 9: Render AST to plain text for search.
	 * Width=0 means no line wrapping. */
	*out_plain = cmark_render_plaintext (ast, opts, 0);

	/* Step 10: Free parser (AST survives independently) */
	cmark_parser_free (parser);

	*out_ast = ast;
	return TRUE;
}

/*
 * markdown_store_results:
 * @md:         the MarkdownDocument instance
 * @uri:        original document URI
 * @filename:   local filesystem path (for base_dir)
 * @ast:        cmark AST root (ownership transferred to md)
 * @html_cmark: HTML rendered by cmark (malloc'd, caller
 *              still owns and must free() after this call)
 * @plain_cmark: plain text rendered by cmark (malloc'd,
 *               caller still owns and must free() after
 *               this call)
 *
 * Clears previous document state, injects heading
 * anchors into the HTML, stores all results in the
 * MarkdownDocument struct, computes the base directory,
 * and builds the TOC links model.
 *
 * Note on memory management: cmark allocates strings
 * with libc malloc(), requiring free().  GLib strings
 * use g_malloc(), requiring g_free().  This function
 * copies the cmark strings into GLib-managed memory
 * so the caller can free() the originals afterward.
 */
static void
markdown_store_results (MarkdownDocument *md,
                        const char       *uri,
                        const gchar      *filename,
                        cmark_node       *ast,
                        const char       *html_cmark,
                        const char       *plain_cmark)
{
	gchar *html_with_anchors;

	/* Step 11: Inject anchor IDs into heading tags */
	if (!md->anchor_counts) {
		md->anchor_counts = g_hash_table_new_full (
			g_str_hash, g_str_equal,
			g_free, NULL);
	}
	html_with_anchors = inject_heading_anchors (
		html_cmark, md->anchor_counts);

	/* Step 12: Store results in struct fields.
	 * Clear previous state before populating. */
	markdown_document_clear (md);

	md->ast_root = ast;
	md->plain_text = g_strdup (plain_cmark);
	md->html_fragment = html_with_anchors;
	md->html_content = markdown_build_html_document (
		md->html_fragment, md->night_mode);
	md->uri = g_strdup (uri);

	{
		gchar *dirpath = g_path_get_dirname (filename);
		gchar *dir_uri = g_filename_to_uri (dirpath,
		                                     NULL, NULL);
		/* Trailing slash required for WebKit to resolve
		 * relative URLs against this directory, not its
		 * parent.  g_filename_to_uri() does not add one. */
		md->base_dir = g_strconcat (dir_uri, "/", NULL);
		g_free (dir_uri);
		g_free (dirpath);
	}
	g_debug ("base_dir=%s", md->base_dir);

	/* Step 13: Check for headings and build TOC */
	md->has_headings = ast_has_headings (md->ast_root);
	if (md->has_headings) {
		md->links_model = build_links_model (
			md->ast_root, md->anchor_counts);
		g_debug ("TOC built: %d headings",
			 gtk_tree_model_iter_n_children (
				 GTK_TREE_MODEL (md->links_model), NULL));
	}
}

/* --- EvDocument Virtual Method Implementations --- */

static gboolean
markdown_document_load (EvDocument  *document,
                        const char  *uri,
                        GError     **error)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (document);
	gchar *filename = NULL;
	gchar *md_text = NULL;
	gsize md_len = 0;
	cmark_node *ast = NULL;
	char *html_cmark = NULL;
	char *plain_cmark = NULL;

	/* Phase 1: Read file and convert to UTF-8 */
	if (!markdown_read_file (uri, &md_text, &md_len,
	                         &filename, error))
		return FALSE;

	/* Phase 2: Parse markdown and render to HTML */
	if (!markdown_parse_and_render (md_text, md_len,
	                                &ast, &html_cmark,
	                                &plain_cmark,
	                                error)) {
		g_free (md_text);
		g_free (filename);
		return FALSE;
	}

	g_free (md_text);

	/* Phase 3: Store results in document struct.
	 * Note on memory management: cmark allocates with
	 * libc malloc(), requiring free().  GLib strings
	 * use g_malloc(), requiring g_free(). */
	markdown_store_results (md, uri, filename,
	                        ast, html_cmark,
	                        plain_cmark);

	/* cmark strings allocated with malloc(), not g_malloc() */
	free (html_cmark);
	free (plain_cmark);
	g_free (filename);

	return TRUE;
}

static int
markdown_document_get_n_pages (EvDocument *document)
{
	return 1;
}

static EvPage *
markdown_document_get_page (EvDocument *document,
                            gint        index)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (document);
	EvPage *page = ev_page_new (index);

	page->backend_page =
		(EvBackendPage) g_strdup (md->html_content);
	page->backend_destroy_func =
		(EvBackendPageDestroyFunc) g_free;

	/* Attach base_dir for EvWebView load dispatch */
	if (md->base_dir) {
		g_object_set_data_full (
			G_OBJECT (page), "base-uri",
			g_strdup (md->base_dir), g_free);
	}
	g_debug ("page base-uri=%s",
		 md->base_dir ? md->base_dir : "(null)");

	return page;
}

static gboolean
markdown_document_save (EvDocument  *document,
                        const char  *uri,
                        GError     **error)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (document);

	return ev_xfer_uri_simple (md->uri, uri, error);
}

static EvDocumentInfo *
markdown_document_get_info (EvDocument *document)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (document);
	EvDocumentInfo *info = g_new0 (EvDocumentInfo, 1);

	info->fields_mask = EV_DOCUMENT_INFO_TITLE |
	                    EV_DOCUMENT_INFO_N_PAGES;
	info->n_pages = 1;

	/* Walk AST for first H1 as document title */
	if (md->ast_root) {
		cmark_iter *iter = cmark_iter_new (md->ast_root);
		cmark_event_type ev;

		while ((ev = cmark_iter_next (iter))
		       != CMARK_EVENT_DONE) {
			cmark_node *node =
				cmark_iter_get_node (iter);
			if (ev == CMARK_EVENT_ENTER &&
			    cmark_node_get_type (node)
			    == CMARK_NODE_HEADING &&
			    cmark_node_get_heading_level (node)
			    == 1) {
				gchar *text =
					cmark_heading_get_text (node);
				info->title = text;
				break;
			}
		}
		cmark_iter_free (iter);
	}

	/* Fallback to filename if no H1 found */
	if (!info->title && md->uri) {
		gchar *filename = g_filename_from_uri (
			md->uri, NULL, NULL);
		if (filename) {
			info->title = g_path_get_basename (
				filename);
			g_free (filename);
		}
	}

	return info;
}

static gboolean
markdown_document_get_backend_info (EvDocument           *document,
                                    EvDocumentBackendInfo *info)
{
	info->name = "Markdown Backend (cmark-gfm)";
	info->version = "1.0";
	return TRUE;
}

/* --- Night Mode --- */

static void
markdown_document_toggle_night_mode (EvDocument *document,
                                     gboolean    night)
{
#if 0
	g_print ("[NIGHT-DBG] markdown-document.c: "
		 "toggle_night_mode: night=%d\n",
		 night);
#endif

	MarkdownDocument *md = MARKDOWN_DOCUMENT (document);

	g_return_if_fail (MARKDOWN_IS_DOCUMENT (md));

	md->night_mode = night;

	/* Rewrap stored HTML fragment with new CSS */
	g_free (md->html_content);
	md->html_content = markdown_build_html_document (
		md->html_fragment, md->night_mode);
}

static void
markdown_document_check_add_night_sheet (EvDocument *document)
{
	/* No-op for markdown: night CSS is baked into
	 * html_content, not a separate stylesheet file. */
}

/* --- EvDocumentThumbnailsInterface --- */

static void
markdown_document_thumbnails_get_dimensions (
	EvDocumentThumbnails *document,
	EvRenderContext      *rc,
	gint                 *width,
	gint                 *height)
{
	gdouble page_width = MD_THUMB_PAGE_WIDTH;
	gdouble page_height = MD_THUMB_PAGE_HEIGHT;

	*width = MAX ((gint)(page_width * rc->scale
	                     + 0.5), 1);
	*height = MAX ((gint)(page_height * rc->scale
	                      + 0.5), 1);
}

static GdkPixbuf *
markdown_document_thumbnails_get_thumbnail (
	EvDocumentThumbnails *document,
	EvRenderContext      *rc,
	gboolean              border)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (document);
	gint width, height;
	cairo_surface_t *surface;
	cairo_t *cr;
	PangoLayout *layout;
	PangoFontDescription *font_desc;
	GdkPixbuf *pixbuf;

	markdown_document_thumbnails_get_dimensions (
		document, rc, &width, &height);

	/* Create Cairo surface at thumbnail size */
	surface = cairo_image_surface_create (
		CAIRO_FORMAT_ARGB32, width, height);
	cr = cairo_create (surface);

	/* Background: white for day, dark for night */
	if (md->night_mode) {
		cairo_set_source_rgb (cr, MD_THUMB_BG_NIGHT_R, MD_THUMB_BG_NIGHT_G, MD_THUMB_BG_NIGHT_B);
	} else {
		cairo_set_source_rgb (cr, 1.0, 1.0, 1.0);
	}
	cairo_paint (cr);

	/* Render plain text preview with Pango */
	layout = pango_cairo_create_layout (cr);
	pango_layout_set_width (layout,
		(width - MD_THUMB_PADDING * 2) * PANGO_SCALE);
	pango_layout_set_ellipsize (layout,
		PANGO_ELLIPSIZE_END);
	pango_layout_set_height (layout,
		(height - MD_THUMB_PADDING * 2) * PANGO_SCALE);

	font_desc = pango_font_description_from_string (
		MD_THUMB_FONT_DESC);
	pango_layout_set_font_description (layout, font_desc);
	pango_font_description_free (font_desc);

	if (md->plain_text && md->plain_text[0] != '\0') {
		pango_layout_set_text (layout,
			md->plain_text, -1);
	} else {
		pango_layout_set_text (layout,
			"(empty document)", -1);
	}

	/* Text color: dark for day, light for night */
	if (md->night_mode) {
		cairo_set_source_rgb (cr, MD_THUMB_TEXT_NIGHT_R, MD_THUMB_TEXT_NIGHT_G, MD_THUMB_TEXT_NIGHT_B);
	} else {
		cairo_set_source_rgb (cr, MD_THUMB_TEXT_DAY_R, MD_THUMB_TEXT_DAY_G, MD_THUMB_TEXT_DAY_B);
	}
	cairo_move_to (cr, MD_THUMB_PADDING, MD_THUMB_PADDING);
	pango_cairo_show_layout (cr, layout);

	g_object_unref (layout);
	cairo_destroy (cr);

	/* Convert to GdkPixbuf */
	pixbuf = ev_document_misc_pixbuf_from_surface (
		surface);
	cairo_surface_destroy (surface);

	if (border) {
		GdkPixbuf *framed;
		framed =
			ev_document_misc_get_thumbnail_frame (
				width, height, pixbuf);
		g_object_unref (pixbuf);
		pixbuf = framed;
	}

	return pixbuf;
}

/* --- EvDocumentFindInterface --- */

static guint
markdown_document_check_for_hits (EvDocumentFind  *find_iface,
                                  EvPage          *page,
                                  const gchar     *search_term,
                                  gboolean         case_sensitive)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (find_iface);

	if (!md->plain_text || !search_term ||
	    search_term[0] == '\0')
		return 0;

	if (case_sensitive) {
		guint count = 0;
		const gchar *p = md->plain_text;
		gsize term_len = strlen (search_term);
		while ((p = strstr (p, search_term)) != NULL) {
			count++;
			p += term_len;
		}
		return count;
	}

	/* Case-insensitive: use UTF-8 casefold + normalize */
	gchar *normalized_text = g_utf8_normalize (
		md->plain_text, -1, G_NORMALIZE_NFC);
	gchar *folded_text = g_utf8_casefold (
		normalized_text, -1);
	gchar *normalized_term = g_utf8_normalize (
		search_term, -1, G_NORMALIZE_NFC);
	gchar *folded_term = g_utf8_casefold (
		normalized_term, -1);

	guint count = 0;
	const gchar *p = folded_text;
	gsize term_len = strlen (folded_term);
	while ((p = strstr (p, folded_term)) != NULL) {
		count++;
		p += term_len;
	}

	g_free (folded_term);
	g_free (normalized_term);
	g_free (folded_text);
	g_free (normalized_text);
	return count;
}

/* find_text returns NULL: WebKit's WebKitFindController
 * handles visual highlighting of search results. This
 * function MUST be wired in iface_init because the
 * ev-document-find.c wrapper calls it without a NULL
 * check. */
static GList *
markdown_document_find_text (EvDocumentFind  *find_iface,
                             EvPage          *page,
                             const gchar     *text,
                             gboolean         case_sensitive)
{
	return NULL;
}

/* --- EvDocumentLinksInterface --- */

static gboolean
markdown_document_links_has_document_links (EvDocumentLinks *links)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (links);
	return md->has_headings;
}

static GtkTreeModel *
markdown_document_links_get_links_model (EvDocumentLinks *links)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (links);

	if (md->links_model)
		return g_object_ref (md->links_model);

	return NULL;
}

static EvMappingList *
markdown_document_links_get_links (EvDocumentLinks *document_links,
                                   EvPage          *page)
{
	return NULL;
}

/* --- GObject Lifecycle --- */

static void
markdown_document_clear (MarkdownDocument *md)
{
	g_clear_pointer (&md->uri, g_free);
	g_clear_pointer (&md->base_dir, g_free);
	g_clear_pointer (&md->html_fragment, g_free);
	g_clear_pointer (&md->html_content, g_free);
	g_clear_pointer (&md->plain_text, g_free);

	if (md->ast_root) {
		cmark_node_free (md->ast_root);
		md->ast_root = NULL;
	}

	g_clear_object (&md->links_model);
	md->has_headings = FALSE;
}

static void
markdown_document_finalize (GObject *object)
{
	MarkdownDocument *md = MARKDOWN_DOCUMENT (object);

	markdown_document_clear (md);

	g_clear_pointer (&md->anchor_counts,
	                 g_hash_table_unref);

	G_OBJECT_CLASS (markdown_document_parent_class)->finalize (object);
}

static void
markdown_document_class_init (MarkdownDocumentClass *klass)
{
	GObjectClass    *gobject_class = G_OBJECT_CLASS (klass);
	EvDocumentClass *ev_document_class = EV_DOCUMENT_CLASS (klass);

	gobject_class->finalize = markdown_document_finalize;
	ev_document_class->load = markdown_document_load;
	ev_document_class->save = markdown_document_save;
	ev_document_class->get_n_pages = markdown_document_get_n_pages;
	ev_document_class->get_info = markdown_document_get_info;
	ev_document_class->get_page = markdown_document_get_page;
	ev_document_class->get_backend_info = markdown_document_get_backend_info;
	ev_document_class->toggle_night_mode = markdown_document_toggle_night_mode;
	ev_document_class->check_add_night_sheet = markdown_document_check_add_night_sheet;
}

static void
markdown_document_init (MarkdownDocument *md)
{
	md->uri = NULL;
	md->base_dir = NULL;
	md->html_fragment = NULL;
	md->html_content = NULL;
	md->plain_text = NULL;
	md->ast_root = NULL;
	md->night_mode = FALSE;
	md->links_model = NULL;
	md->has_headings = FALSE;
	md->anchor_counts = g_hash_table_new_full (
		g_str_hash, g_str_equal, g_free, NULL);
}

/* --- Interface Init Functions --- */

static void
markdown_document_document_thumbnails_iface_init (EvDocumentThumbnailsInterface *iface)
{
	iface->get_thumbnail = markdown_document_thumbnails_get_thumbnail;
	iface->get_dimensions = markdown_document_thumbnails_get_dimensions;
}

static void
markdown_document_document_find_iface_init (EvDocumentFindInterface *iface)
{
	iface->check_for_hits = markdown_document_check_for_hits;
	iface->find_text = markdown_document_find_text;
}

static void
markdown_document_document_links_iface_init (EvDocumentLinksInterface *iface)
{
	iface->has_document_links = markdown_document_links_has_document_links;
	iface->get_links_model = markdown_document_links_get_links_model;
	iface->get_links = markdown_document_links_get_links;
}
