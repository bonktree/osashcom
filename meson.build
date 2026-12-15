project(
  'osashcom',
  'c',
  meson_version : '>= 1.3.0',
  version : '0.2',
  license : 'GPL-2.0-or-later',
  default_options : ['warning_level=2'],
)

sources = [
  'osashcom.c',
]

exe = executable(
  'osashcom',
  sources,
  install : true,
)

test('basic', exe)
