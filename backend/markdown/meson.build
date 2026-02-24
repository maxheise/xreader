markdown_sources = [
    'markdown-document.c',
    'markdown-document.h',
]

markdown_deps = [
    glib,
    gtk,
    cmark_gfm_dep,
]

shared_module(
    'markdowndocument',
    markdown_sources,
    link_with: [libdocument],
    link_args: ['-Wl,-Bsymbolic', '-Wl,-z,relro', '-Wl,-z,now'],
    include_directories: include_dirs,
    dependencies: markdown_deps,
    install: true,
    install_dir: backendsdir,
)

custom_target(
    'markdown_backend',
    input: 'markdowndocument.xreader-backend.in',
    output: 'markdowndocument.xreader-backend',
    command: [intltool_merge, '-d', '-u', po_dir, '@INPUT@', '@OUTPUT@'],
    install: true,
    install_dir: backendsdir,
)
