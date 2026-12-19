project(
  'osashcom',
  'c',
  meson_version : '>= 1.3.0',
  version : '0.3',
  license : 'GPL-2.0-or-later',
  default_options : ['warning_level=2', 'c_std=c99', 'werror=true'],
)

if host_machine.system() == 'linux'
  add_project_arguments('-D_GNU_SOURCE', language : 'c')
endif

conf = configuration_data()
conf.set('PROJECT_VERSION', meson.project_version())

subdir('daemon')
# The tests in tests/ include the daemon's headers and the generated osashcom.h.
daemon_inc = include_directories('daemon')
root_inc = include_directories('.')

osashcom_h = configure_file(
  input : 'daemon/osashcom.h.in',
  output : 'osashcom.h',
  configuration : conf,
)

exe = executable(
  'osashcom',
  sources,
  osashcom_h,
  include_directories : daemon_inc,
  install : true,
)

subdir('tests')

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
