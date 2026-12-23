from pathlib import Path

p = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/etnaviv/etnaviv_drv.h')
s = p.read_text()
macro = '''
/*
 * hws10101u: the 5.10 driver uses the 5.9+ drm_gem_object_put() semantics,
 * i.e. no drm_device.struct_mutex required.  5.4's plain drm_gem_object_put()
 * demands that lock (and WARNs without it), while 5.4 provides the exact
 * unlocked variant this driver expects.  Map it so object teardown stays
 * serialized on object_name_lock instead of racing with GEM_CLOSE.
 */
#define drm_gem_object_put(obj) drm_gem_object_put_unlocked(obj)
'''
if 'drm_gem_object_put_unlocked(obj)' not in s:
    if not s.endswith('\n'):
        s += '\n'
    s += macro
    p.write_text(s)
    print('macro appended to', p)
else:
    print('macro already present')
