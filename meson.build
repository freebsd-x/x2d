# ── sdk/x2d — a 2D canvas for apps, games and tools ──────────────────────────
# Included via subdir('sdk/x2d') from the root meson.build, after sdk/xrender (it stands on
# the rasteriser and the fonts) and before sdk/xkit (whose CanvasWidget shows it).
# Exports:
#   libx2d, libx2d_gpu — static_library targets; libfbx-ui takes them whole, as it does libxkit
#   x2d_dep  — for programs without the toolkit: libx2d and xrender_dep
#   x2d_gpu_dep — that, and drawing by the graphics card

x2d_inc = include_directories('include', '../xrender/include')

libx2d = static_library('x2d',
  'src/painter.cc', 'src/painter_text.cc', 'src/renderer.cc',
  include_directories : x2d_inc,
  # (not linked with libxrender here: whoever links the program does, once)
  dependencies : [xraster_dep, freetype_dep, harfbuzz_dep])

x2d_dep = declare_dependency(link_with : libx2d, include_directories : x2d_inc, dependencies : [xrender_dep, xraster_dep])

# The same drawings by the graphics card (x2d/gpu.h), on Vulkan. A library of its own, so
# that a tool that only wants the processor's drawing needn't have Vulkan. Its shaders go
# into it: an app in the sandbox opens no files.
x2d_shaders = []
foreach s : ['draw.vert', 'draw.frag']
  x2d_shaders += custom_target('x2d_' + s.underscorify(),
    input : 'shaders' / s, output : 'x2d_' + s + '.inc',
    command : [glslc, '-O', '--target-env=vulkan1.0', '-Werror', '-mfmt=c', '@INPUT@', '-o', '@OUTPUT@'])
endforeach
libx2d_gpu = static_library('x2d_gpu', 'src/gpu.cc', x2d_shaders,
  include_directories : x2d_inc,
  cpp_args : ['-Wno-missing-designated-field-initializers'],
  dependencies : [vulkan_dep, xraster_dep])
x2d_gpu_dep = declare_dependency(link_with : libx2d_gpu, dependencies : [x2d_dep, vulkan_dep])

# How long a full-window canvas takes, by the processor and by the card (no desktop needed).
executable('x2d_bench', 'tools/x2d_bench.cc', dependencies : [x2d_gpu_dep], install : false)

if gtest_dep.found()
  test('x2d Painter',
    executable('x2d_painter_test', 'tests/unit/painter_test.cc', dependencies : [gtest_dep, x2d_dep]),
    suite : 'unit')
  test('x2d on the graphics card',
    executable('x2d_gpu_test', 'tests/unit/gpu_test.cc', dependencies : [gtest_dep, x2d_gpu_dep]),
    suite : 'unit')
endif
