from pathlib import Path

p = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/etnaviv/etnaviv_gem_prime.c')
s = p.read_text()

old = """static int etnaviv_gem_prime_mmap_obj(struct etnaviv_gem_object *etnaviv_obj,
		struct vm_area_struct *vma)
{
	int ret;

	ret = dma_buf_mmap(etnaviv_obj->base.dma_buf, vma, 0);
	if (!ret) {
		/* Drop the reference acquired by drm_gem_mmap_obj(). */
		drm_gem_object_put_unlocked(&etnaviv_obj->base);
	}

	return ret;
}"""

new = """static int etnaviv_gem_prime_mmap_obj(struct etnaviv_gem_object *etnaviv_obj,
		struct vm_area_struct *vma)
{
	/*
	 * hws10101u: revert 963b2e8c on this board.  That upstream fix drops
	 * the reference taken by drm_gem_mmap_obj() because their exporters
	 * replace the vma ops, so drm_gem_vm_close() never runs.  Our CMA heap
	 * (hi3620-fbheap.c) implements dma_buf_ops.mmap with remap_pfn_range
	 * only and leaves etnaviv's vm_ops in place, so munmap DOES call
	 * drm_gem_vm_close() and drops that reference there.  The extra put
	 * freed the GEM one reference early: RELEASE with handle_count=1 and
	 * refs=0, followed by a GEM_CLOSE refcount underflow.
	 */
	return dma_buf_mmap(etnaviv_obj->base.dma_buf, vma, 0);
}"""

assert old in s, 'prime mmap block not found'
p.write_text(s.replace(old, new, 1))
print('reverted 963b2e8c put')
