rst2man = find_program('rst2man', 'rst2man.py', required : false)
manpage = files('manpage.py')
man_source = files('osashcom.rst')
if rst2man.found()
  custom_target('osashcom.8',
    input : man_source,
    output : 'osashcom.8',
    command : [manpage, '@INPUT@', meson.project_version(), rst2man, '@OUTPUT@'],
    install : true,
    install_dir : get_option('mandir') / 'man8',
  )
endif
summary({'rst2man (the manual page)': rst2man.found()}, section : 'Programs', bool_yn : true)
