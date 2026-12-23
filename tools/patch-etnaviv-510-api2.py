from pathlib import Path

base = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/etnaviv')

# 1) drm_debug_enabled() -> direct mask test (all remaining sites).
p = base / 'etnaviv_buffer.c'
s = p.read_text()
n = s.count('drm_debug_enabled(DRM_UT_DRIVER)')
s = s.replace('drm_debug_enabled(DRM_UT_DRIVER)', '(drm_debug & DRM_UT_DRIVER)')
p.write_text(s)
print('buffer.c replaced', n)

# 2) dma_resv_reserve_fences() is the 5.12+ name.
p = base / 'etnaviv_gem_submit.c'
s = p.read_text()
assert 'dma_resv_reserve_fences(' in s
s = s.replace('dma_resv_reserve_fences(', 'dma_resv_reserve_shared(')
p.write_text(s)
print('gem_submit.c ok')

# 3+4+5) etnaviv_gem.c: prime sg signature and userptr page pinning.
p = base / 'etnaviv_gem.c'
s = p.read_text()

old = """		sgt = drm_prime_pages_to_sg(etnaviv_obj->base.dev,
					    etnaviv_obj->pages, npages);
"""
new = """		sgt = drm_prime_pages_to_sg(etnaviv_obj->pages, npages);
"""
assert old in s
s = s.replace(old, new, 1)

old = """	might_lock_read(&current->mm->mmap_lock);
"""
new = """	might_lock_read(&current->mm->mmap_sem);
"""
assert old in s
s = s.replace(old, new, 1)

old = """		ret = pin_user_pages_fast(ptr, num_pages,
					  FOLL_WRITE | FOLL_FORCE, pages);
		if (ret < 0) {
			unpin_user_pages(pvec, pinned);
"""
new = """		ret = get_user_pages_fast(ptr, num_pages,
					  !userptr->ro ? FOLL_WRITE : 0, pages);
		if (ret < 0) {
			release_pages(pvec, pinned);
"""
assert old in s
s = s.replace(old, new, 1)

s = s.replace("""		unpin_user_pages(etnaviv_obj->pages, npages);
""", """		release_pages(etnaviv_obj->pages, npages);
""", 1)

p.write_text(s)
print('gem.c ok')
