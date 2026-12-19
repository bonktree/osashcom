# What is installed besides the binary: the unit under the prefix, the SysV
# script and its configuration under sysconfdir, with the paths the options
# of the root meson.build say in place of their placeholders.
configure_file(
  input : 'systemd/system/osashcom@.service.in',
  output : 'osashcom@.service',
  configuration : conf,
  install : true,
  install_dir : get_option('prefix') / 'lib/systemd/system',
)
configure_file(
  input : 'init.d/osashcom.in',
  output : 'osashcom',
  configuration : conf,
  install : true,
  install_dir : get_option('sysconfdir') / 'init.d',
  install_mode : 'rwxr-xr-x',
)
install_data(
  'sysconfig/osashcom',
  install_dir : get_option('sysconfdir') / 'sysconfig',
)
