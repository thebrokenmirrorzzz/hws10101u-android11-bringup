from pathlib import Path

base = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/etnaviv')

# 1) sched entity: 5.10 passes a priority, 5.4 uses the rq from the scheduler.
p = base / 'etnaviv_drv.c'
s = p.read_text()
old = """		struct drm_gpu_scheduler *sched;

		if (gpu) {
			sched = &gpu->sched;
			drm_sched_entity_init(&ctx->sched_entity[i],
					      DRM_SCHED_PRIORITY_NORMAL, &sched,
					      1, NULL);
			}
"""
new = """		struct drm_sched_rq *rq;

		if (gpu) {
			rq = &gpu->sched.sched_rq[DRM_SCHED_PRIORITY_NORMAL];
			drm_sched_entity_init(&ctx->sched_entity[i],
					      &rq, 1, NULL);
			}
"""
assert old in s, 'drv.c entity block not found'
p.write_text(s.replace(old, new, 1))
print('patched', p)

# 2) drm_prime_pages_to_sg lost the dev argument after 5.10.
p = base / 'etnaviv_gem_prime.c'
s = p.read_text()
old = "\treturn drm_prime_pages_to_sg(obj->dev, etnaviv_obj->pages, npages);"
new = "\treturn drm_prime_pages_to_sg(etnaviv_obj->pages, npages);"
assert old in s, 'gem_prime pages_to_sg call not found'
p.write_text(s.replace(old, new, 1))
print('patched', p)

# 3) drm_debug_enabled() is 5.11+; 5.4 tests the drm_debug mask directly.
p = base / 'etnaviv_buffer.c'
s = p.read_text()
old = "\tif (drm_debug_enabled(DRM_UT_DRIVER))"
new = "\tif (drm_debug & DRM_UT_DRIVER)"
assert old in s, 'buffer.c drm_debug_enabled not found'
p.write_text(s.replace(old, new, 1))
print('patched', p)

# 4) __vmalloc() still takes a page protection argument on 5.4.
p = base / 'etnaviv_dump.c'
s = p.read_text()
old = """	iter.start = __vmalloc(file_size, GFP_KERNEL | __GFP_NOWARN |
			__GFP_NORETRY);"""
new = """	iter.start = __vmalloc(file_size, GFP_KERNEL | __GFP_NOWARN |
			__GFP_NORETRY, PAGE_KERNEL);"""
assert old in s, 'dump.c __vmalloc not found'
p.write_text(s.replace(old, new, 1))
print('patched', p)
