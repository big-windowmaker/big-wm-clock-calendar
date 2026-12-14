# SPDX-License-Identifier: GPL-2.0-or-later
test_env = ['LC_ALL=C.UTF-8', 'TZ=America/Sao_Paulo', 'G_DEBUG=fatal-criticals']

test('face', executable('test-face', 'test-face.c', dependencies: core_dep), env: test_env)
test('store', executable('test-store', 'test-store.c', dependencies: core_dep), env: test_env)
test('agenda', executable('test-agenda', 'test-agenda.c', dependencies: core_dep), env: test_env)
test('calendars', executable('test-calendars', 'test-calendars.c', dependencies: core_dep), env: test_env)
test('settings', executable('test-settings', 'test-settings.c', dependencies: core_dep), env: test_env)
test('sun', executable('test-sun', 'test-sun.c', dependencies: core_dep), env: test_env)
test('rule', executable('test-rule', 'test-rule.c', dependencies: core_dep), env: test_env)
test('dav', executable('test-dav', 'test-dav.c', '../src/cc-dav.c', dependencies: core_dep), env: test_env)
test('secret', executable('test-secret', 'test-secret.c', '../src/cc-secret.c', dependencies: [core_dep, libsecret]),
     env: test_env)
python = find_program('python3')
# the sync with Google's and Microsoft's servers replaced by the test's
sync_oauth_exe = executable('big-wm-calendar-sync-oauth', sync_sources, c_args: [sync_args, '-DCC_OAUTH_FROM_ENV'],
                            dependencies: [core_dep, libsoup, libsecret, json_glib])
test('sync', python, args: [files('test-sync.py'), sync_exe, sync_oauth_exe], timeout: 120)
desktop_validate = find_program('desktop-file-validate', required: false)
if desktop_validate.found()
  test('desktop', desktop_validate, args: [desktop])
endif
