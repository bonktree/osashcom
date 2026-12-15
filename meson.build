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

install_data(
  'etc/systemd/system/osashcom@.service',
  install_dir : '/etc/systemd/system',
)
install_data(
  'etc/init.d/osashcom',
  install_dir : '/etc/init.d',
  install_mode : 'rwxr-xr-x',
)
install_data(
  'etc/sysconfig/osashcom',
  install_dir : '/etc/sysconfig',
)
