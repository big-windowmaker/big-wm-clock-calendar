# SPDX-License-Identifier: GPL-2.0-or-later
project('big-wm-clock-calendar', 'c',
  version: '0.2.0',
  license: 'GPL-2.0-or-later',
  meson_version: '>= 0.62',
  default_options: ['c_std=gnu11', 'warning_level=2', 'buildtype=debugoptimized', 'b_ndebug=if-release'])

cc = meson.get_compiler('c')
add_project_arguments(
  '-DG_LOG_DOMAIN="big-wm-clock-calendar"',
  '-DGETTEXT_PACKAGE="big-wm-clock-calendar"',
  '-DLOCALEDIR="@0@"'.format(get_option('prefix') / get_option('localedir')),
  '-DCC_VERSION="@0@"'.format(meson.project_version()),
  '-DCC_GOOGLE_CLIENT_ID="@0@"'.format(get_option('google_client_id')),
  '-DCC_MICROSOFT_CLIENT_ID="@0@"'.format(get_option('microsoft_client_id')),
  '-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_76',
  cc.get_supported_arguments('-Wno-unused-parameter', '-Wno-missing-field-initializers',
                             '-Wshadow', '-Wformat=2', '-Werror=implicit-function-declaration'),
  language: 'c')

glib = dependency('glib-2.0', version: '>= 2.76')
cairo = dependency('cairo')
pangocairo = dependency('pangocairo')
gio = dependency('gio-2.0', version: '>= 2.76')
libical = dependency('libical', version: '>= 4.0')
libm = cc.find_library('m')

core_lib = static_library('cccore',
  files('src/cc-face.c', 'src/cc-store.c', 'src/cc-agenda.c', 'src/cc-settings.c', 'src/cc-calendars.c',
        'src/cc-rule.c', 'src/cc-sun.c'),
  dependencies: [glib, gio, libical, cairo, pangocairo, libm])
core_dep = declare_dependency(link_with: core_lib, include_directories: include_directories('src'),
                              dependencies: [glib, gio, libical, cairo, pangocairo, libm])

x11 = dependency('x11')
xext = dependency('xext')
cairo_xlib = dependency('cairo-xlib')
executable('big-wm-clock-calendar', 'src/cc-dockapp.c', dependencies: [core_dep, x11, xext, cairo_xlib],
           install: true)

libsecret = dependency('libsecret-1')
gtk = dependency('gtk+-3.0', version: '>= 3.24')
gtk_x11 = dependency('gtk+-x11-3.0')
executable('big-wm-calendar',
  files('src/cc-app.c', 'src/cc-popup.c', 'src/cc-window.c', 'src/cc-editor.c', 'src/cc-accounts.c',
        'src/cc-conflicts.c', 'src/cc-secret.c'),
  dependencies: [core_dep, gtk, gtk_x11, x11, libsecret], install: true)

libsoup = dependency('libsoup-3.0')
json_glib = dependency('json-glib-1.0', version: '>= 1.6')
sync_sources = files('src/cc-sync.c', 'src/cc-dav.c', 'src/cc-secret.c', 'src/cc-oauth.c', 'src/cc-graph.c')
sync_args = '-DCC_GOOGLE_CLIENT_SECRET="@0@"'.format(get_option('google_client_secret'))
sync_exe = executable('big-wm-calendar-sync', sync_sources, c_args: sync_args,
           dependencies: [core_dep, libsoup, libsecret, json_glib], install: true)

i18n = import('i18n')
subdir('po')
desktop = i18n.merge_file(input: 'data/io.github.big_windowmaker.ClockCalendar.desktop.in',
                          output: 'io.github.big_windowmaker.ClockCalendar.desktop', type: 'desktop', po_dir: 'po',
                          install: true, install_dir: get_option('datadir') / 'applications')
configure_file(input: 'data/io.github.big_windowmaker.ClockCalendar.service.in',
               output: 'io.github.big_windowmaker.ClockCalendar.service',
               configuration: {'bindir': get_option('prefix') / get_option('bindir')},
               install_dir: get_option('datadir') / 'dbus-1' / 'services')
install_data('data/big-wm-clock-calendar.svg', install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')
install_data('data/big-wm-clock-calendar.plist', install_dir: get_option('datadir') / 'wlmaker' / 'Dockapps.d')

subdir('tests')
