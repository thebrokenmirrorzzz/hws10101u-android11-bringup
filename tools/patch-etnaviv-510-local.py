from pathlib import Path

base = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/etnaviv')

# 1) 5.10 still carries the duplicate drm_gem_free_mmap_offset (6cffb1c27f2d).
p = base / 'etnaviv_gem.c'
s = p.read_text()
old = """	drm_gem_free_mmap_offset(obj);
	etnaviv_obj->ops->release(etnaviv_obj);
	drm_gem_object_release(obj);
"""
new = """	/* hws10101u: 6cffb1c27f2d - drm_gem_object_release() already calls
	 * drm_gem_free_mmap_offset(); the duplicate call corrupted the vma
	 * offset manager and surfaced as a GEM refcount underflow at munmap.
	 */
	etnaviv_obj->ops->release(etnaviv_obj);
	drm_gem_object_release(obj);
"""
assert old in s, 'gem.c duplicate call not found'
p.write_text(s.replace(old, new, 1))
print('gem.c: duplicate free_mmap_offset removed')

# 2) Keep the GPU rail ordering: etnaviv must bind after the TPS62361B rail.
p = base / 'etnaviv_drv.c'
s = p.read_text()
old = "module_init(etnaviv_init);"
new = """/*
 * hws10101u: the GPU rail on this board is brought up by the TPS62361B driver
 * during the i2c3 adapter probe (device_initcall).  etnaviv's bind reads the
 * chip identity through load_gpu() -> etnaviv_gpu_init(), so it has to run
 * after that probe; late_initcall runs after every device_initcall and still
 * before userspace starts.
 */
late_initcall(etnaviv_init);"""
assert old in s, 'drv.c module_init not found'
p.write_text(s.replace(old, new, 1))
print('drv.c: late_initcall')

# 3) Stub the display-bringup counters that hi3620-edc-fb.c reads.  The real
#    accounting hooks of the 5.4 driver are not ported to the 5.10 refresh yet;
#    zeros keep the EDC statistics line linkable.
p = base / 'etnaviv_gpu.c'
s = p.read_text()
anchor = '#include "etnaviv_gpu.h"\n'
assert anchor in s, 'gpu.c include anchor missing'
stub = anchor + '''
/*
 * hws10101u: display bring-up diagnostics, read by hi3620-edc-fb.c's 5 s
 * statistics line.  The 5.4 driver's accounting hooks are not ported to this
 * 5.10 refresh yet, so these report zero for now.
 */
u64 hws_gpu_busy_ns;
unsigned long hws_gpu_busy_jobs;
u64 hws_gpu_busy_max_ns;
u64 hws_gpu_svc_ns;
unsigned long hws_gpu_svc_jobs;
u64 hws_gpu_svc_max_ns;
unsigned long hws_sub_sf;
unsigned long hws_sub_ba;
unsigned long hws_sub_other;
unsigned long hws_sub_total;
unsigned long hws_sub_resolve;
unsigned long hws_clk_bad;
unsigned long hws_clk_samples;
u64 hws_svc_res_ns;
unsigned long hws_svc_res_n;
u64 hws_svc_res_max_ns;
u64 hws_svc_draw_ns;
unsigned long hws_svc_draw_n;
u64 hws_svc_draw_max_ns;
unsigned long hws_bos_hist[6];
unsigned long hws_cmd_hist[5];
unsigned long hws_q_hist[6];
unsigned long hws_svc_hist[9];

void hws_gpu_dump_comms(void) { }
EXPORT_SYMBOL_GPL(hws_gpu_dump_comms);
EXPORT_SYMBOL_GPL(hws_gpu_busy_ns);
EXPORT_SYMBOL_GPL(hws_gpu_busy_jobs);
EXPORT_SYMBOL_GPL(hws_gpu_busy_max_ns);
EXPORT_SYMBOL_GPL(hws_gpu_svc_ns);
EXPORT_SYMBOL_GPL(hws_gpu_svc_jobs);
EXPORT_SYMBOL_GPL(hws_gpu_svc_max_ns);
EXPORT_SYMBOL_GPL(hws_sub_sf);
EXPORT_SYMBOL_GPL(hws_sub_ba);
EXPORT_SYMBOL_GPL(hws_sub_other);
EXPORT_SYMBOL_GPL(hws_sub_total);
EXPORT_SYMBOL_GPL(hws_sub_resolve);
EXPORT_SYMBOL_GPL(hws_clk_bad);
EXPORT_SYMBOL_GPL(hws_clk_samples);
EXPORT_SYMBOL_GPL(hws_svc_res_ns);
EXPORT_SYMBOL_GPL(hws_svc_res_n);
EXPORT_SYMBOL_GPL(hws_svc_res_max_ns);
EXPORT_SYMBOL_GPL(hws_svc_draw_ns);
EXPORT_SYMBOL_GPL(hws_svc_draw_n);
EXPORT_SYMBOL_GPL(hws_svc_draw_max_ns);
EXPORT_SYMBOL_GPL(hws_bos_hist);
EXPORT_SYMBOL_GPL(hws_cmd_hist);
EXPORT_SYMBOL_GPL(hws_q_hist);
EXPORT_SYMBOL_GPL(hws_svc_hist);
'''
s = s.replace(anchor, stub, 1)
p.write_text(s)
print('gpu.c: hws stubs added')
