# ── sdk/x2d — a 2D canvas for apps, games and tools ──────────────────────────
# Included via subdir('sdk/x2d') from the root meson.build, after sdk/xrender (it stands on
# the rasteriser and the fonts) and before sdk/xkit (whose CanvasWidget shows it).
# Exports:
#   libx2d   — static_library target; libfreebsdx-ui takes it whole, as it does libxkit
#   x2d_dep  — for programs without the toolkit: libx2d and xrender_dep

x2d_inc = include_directories('include', '../xrender/include')

libx2d = static_library('x2d',
  'src/painter.cc', 'src/painter_text.cc',
  include_directories : x2d_inc,
  # (not linked with libxrender here: whoever links the program does, once)
  dependencies : [xraster_dep, freetype_dep, harfbuzz_dep])

x2d_dep = declare_dependency(link_with : libx2d, include_directories : x2d_inc, dependencies : [xrender_dep, xraster_dep])

if gtest_dep.found()
  test('x2d Painter',
    executable('x2d_painter_test', 'tests/unit/painter_test.cc', dependencies : [gtest_dep, x2d_dep]),
    suite : 'unit')
endif
