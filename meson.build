project('tinyadbd', 'c',
  version : '1.1.0',
  license : 'Apache-2.0',
  default_options : [
    'c_std=gnu11',
    'warning_level=2',
  ],
)

nolibc = get_option('nolibc')
build_static = get_option('static')
enable_tcp = get_option('tcp')
enable_auth_pw = get_option('auth_password')
enable_auth_rsa = get_option('auth_rsa')

srcs = files(
  'src/main.c',
  'src/transport_usb.c',
  'src/svc_shell.c',
  'src/svc_sync.c',
)

c_args = [
  '-Os',
  '-ffunction-sections',
  '-fdata-sections',
  '-fno-asynchronous-unwind-tables',
  '-fno-unwind-tables',
  '-Wno-unused-parameter',
]

if enable_tcp
  srcs += files('src/transport_tcp.c')
  c_args += ['-DTINYADBD_TCP=1']
endif

if enable_auth_pw or enable_auth_rsa
  srcs += files('src/auth.c')
  if enable_auth_pw
    c_args += ['-DTINYADBD_AUTH_PASSWORD=1']
  endif
  if enable_auth_rsa
    c_args += ['-DTINYADBD_AUTH_RSA=1']
  endif
endif

link_args = [
  '-Wl,--gc-sections',
]

if nolibc
  srcs += files('src/nolibc_crt.c')
  c_args += [
    '-DTINYADBD_NOLIBC=1',
    '-fno-stack-protector',
    '-fno-ident',
    '-fno-builtin',
    '-fno-pic',
    '-fno-pie',
  ]
  link_args += [
    '-nostdlib',
    '-static',
    '-no-pie',
    '-Wl,--build-id=none',
    '-lgcc',
  ]
else
  c_args += ['-D_GNU_SOURCE']
  if build_static
    link_args += ['-static']
  endif
endif

executable('tinyadbd',
  srcs,
  c_args : c_args,
  link_args : link_args,
  include_directories : include_directories('src'),
  install : true,
)
