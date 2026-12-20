# In addition to this, there also are integration tests
# that require external setups (see doc/testing.rst).

test('banner', executable('test-banner', 'test-banner.c', '../daemon/banner.c',
  include_directories : daemon_inc))

test('virt', executable('test-virt', 'test-virt.c', '../daemon/virt.c',
  include_directories : daemon_inc))

test('cli', find_program('cli.sh'),
  args : [exe.full_path(), meson.project_version()],
  depends : exe
)

# The header of the manual page (doc/man/): the version is that of the
# project, the date the one SOURCE_DATE_EPOCH gives; only where rst2man is.
if rst2man.found()
  test('man', find_program('man.sh'),
    args : [manpage, man_source, rst2man, meson.project_version()])
endif

# The oracle of the banner scanner: the same two patterns run through re2c,
# compared with the hand-written automaton on random streams (banner/).
# re2c is needed for nothing else, so the test is only set up where it is.
# The two scanners are compiled apart, and stay so even in a build with
# link-time optimization: what one compiler bug could do to both at once
# is not what the test is after.
re2c = find_program('re2c', required : false)
if re2c.found()
  oracle = custom_target('banner-generated.c',
    input : 'banner/banner.re',
    output : 'banner-generated.c',
    command : [re2c, '--no-generation-date', '-o', '@OUTPUT@', '@INPUT@'],
  )
  test('banner-oracle', executable('fuzz-banner',
    'banner/fuzz-banner.c', '../daemon/banner.c', oracle,
    override_options : ['b_lto=false'],
    include_directories : daemon_inc))
endif
summary({'re2c (the banner-oracle test)': re2c.found()}, section : 'Programs', bool_yn : true)

# The broker over a pty, with a stand-in for sshd (sshd-stand-in.c) behind
# it: a second copy of the broker is built to run the stand-in in place of
# sshd, and to look a sshd named without a slash up in the directory of
# the stand-in; test-pty.c plays the client on the other end of the pty,
# one scenario per test.
stand_in = executable('sshd-stand-in', 'sshd-stand-in.c')
pty_broker = executable('osashcom-under-test', sources, osashcom_h,
  c_args : ['-DSSHD_PATH="@0@"'.format(stand_in.full_path()),
            '-DSECURE_PATH="@0@"'.format(fs.parent(stand_in.full_path()))],
  include_directories : [daemon_inc, root_inc])
test_pty = executable('test-pty', 'test-pty.c',
  include_directories : [daemon_inc, root_inc])
foreach scenario : ['banner-grace', 'banner-timeout', 'drain-slow', 'idle-line', 'junk',
                    'new-client', 'restart', 'sessions', 'sshd-arguments', 'stop-idle',
                    'stop-stalled', 'stopped']
  test('pty-' + scenario, test_pty,
    args : [pty_broker.full_path(), scenario],
    depends : [pty_broker, stand_in],
    timeout : 60)
endforeach
