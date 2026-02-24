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

#ifndef __MARKDOWN_DOCUMENT_H__
#define __MARKDOWN_DOCUMENT_H__

#include "ev-document.h"

G_BEGIN_DECLS

#define MARKDOWN_TYPE_DOCUMENT             (markdown_document_get_type ())
#define MARKDOWN_DOCUMENT(obj)             (G_TYPE_CHECK_INSTANCE_CAST ((obj), MARKDOWN_TYPE_DOCUMENT, MarkdownDocument))
#define MARKDOWN_IS_DOCUMENT(obj)          (G_TYPE_CHECK_INSTANCE_TYPE ((obj), MARKDOWN_TYPE_DOCUMENT))

typedef struct _MarkdownDocument MarkdownDocument;

GType                 markdown_document_get_type (void) G_GNUC_CONST;

G_MODULE_EXPORT GType register_xreader_backend  (GTypeModule *module);

G_END_DECLS

#endif /* __MARKDOWN_DOCUMENT_H__ */
