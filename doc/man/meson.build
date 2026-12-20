rst2man = find_program('rst2man', 'rst2man.py', required : false)
if rst2man.found()
  custom_target('osashcom.8',
    input : 'osashcom.rst',
    output : 'osashcom.8',
    command : [rst2man, '--strict', '@INPUT@', '@OUTPUT@'],
    install : true,
    install_dir : get_option('mandir') / 'man8',
  )
endif
summary({'rst2man (the manual page)': rst2man.found()}, section : 'Programs', bool_yn : true)
