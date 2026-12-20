project(
  'osashcom',
  'c',
  meson_version : '>= 1.3.0',
  version : '0.4',
  license : 'GPL-2.0-or-later',
  default_options : ['warning_level=2', 'c_std=c99', 'werror=true'],
)

if host_machine.system() == 'linux'
  add_project_arguments('-D_GNU_SOURCE', language : 'c')
endif

fs = import('fs')

conf = configuration_data()
conf.set('PROJECT_VERSION', meson.project_version())
# The installed files name the binary under the prefix and the rest under
# sysconfdir, both of which Meson's options say; sysconfdir may be relative.
sysconfdir = get_option('sysconfdir')
if not fs.is_absolute(sysconfdir)
  sysconfdir = get_option('prefix') / sysconfdir
endif
conf.set('PREFIX', get_option('prefix'))
conf.set('SYSCONFDIR', sysconfdir)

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

subdir('doc/man')

subdir('tests')

subdir('etc')
