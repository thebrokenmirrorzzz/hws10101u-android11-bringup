from pathlib import Path

# Add hwsgem lifecycle prints around every refcount operation that can touch a
# dma-buf backed GEM object.  Only dma_buf carrying objects are printed (the
# widget/gralloc buffers that trigger the refcount underflow); plain render
# targets would flood the serial link.
p = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/drm_gem.c')
s = p.read_text()

# 1) handle creation: one shared ref for the first handle.
a_old = """	WARN_ON(!mutex_is_locked(&dev->object_name_lock));
	if (obj->handle_count++ == 0)
		drm_gem_object_get(obj);
"""
a_new = a_old + """	if (obj->dma_buf)
		pr_err("hwsgem: hcreate obj=%px comm=%s pid=%d hc=%d refs=%d dbuf=%px attach=%px\\n",
		       obj, current->comm, task_pid_nr(current), obj->handle_count,
		       kref_read(&obj->refcount), obj->dma_buf, obj->import_attach);
"""
assert a_old in s
s = s.replace(a_old, a_new, 1)

# 2) handle release: the shared handle ref is only dropped at the last handle.
b_old = """	mutex_lock(&dev->object_name_lock);
	if (--obj->handle_count == 0) {
		drm_gem_object_handle_free(obj);
		drm_gem_object_exported_dma_buf_free(obj);
		final = true;
	}
	mutex_unlock(&dev->object_name_lock);
"""
b_new = """	mutex_lock(&dev->object_name_lock);
	if (--obj->handle_count == 0) {
		drm_gem_object_handle_free(obj);
		drm_gem_object_exported_dma_buf_free(obj);
		final = true;
	}
	mutex_unlock(&dev->object_name_lock);
	if (obj->dma_buf)
		pr_err("hwsgem: hput obj=%px comm=%s pid=%d hc=%d refs=%d dbuf=%px final=%d\\n",
		       obj, current->comm, task_pid_nr(current), obj->handle_count,
		       kref_read(&obj->refcount), obj->dma_buf, final);
"""
assert b_old in s
s = s.replace(b_old, b_new, 1)

# 3) mmap reference (one per vma).
c_old = """void drm_gem_vm_open(struct vm_area_struct *vma)
{
	struct drm_gem_object *obj = vma->vm_private_data;

	drm_gem_object_get(obj);
}
"""
c_new = """void drm_gem_vm_open(struct vm_area_struct *vma)
{
	struct drm_gem_object *obj = vma->vm_private_data;

	drm_gem_object_get(obj);
	if (obj->dma_buf)
		pr_err("hwsgem: vmopen obj=%px comm=%s pid=%d hc=%d refs=%d\\n",
		       obj, current->comm, task_pid_nr(current), obj->handle_count,
		       kref_read(&obj->refcount));
}
"""
assert c_old in s
s = s.replace(c_old, c_new, 1)

d_old = """void drm_gem_vm_close(struct vm_area_struct *vma)
{
	struct drm_gem_object *obj = vma->vm_private_data;

	drm_gem_object_put_unlocked(obj);
}
"""
d_new = """void drm_gem_vm_close(struct vm_area_struct *vma)
{
	struct drm_gem_object *obj = vma->vm_private_data;

	if (obj->dma_buf)
		pr_err("hwsgem: vmclose obj=%px comm=%s pid=%d hc=%d refs=%d\\n",
		       obj, current->comm, task_pid_nr(current), obj->handle_count,
		       kref_read(&obj->refcount));
	drm_gem_object_put_unlocked(obj);
}
"""
assert d_old in s
s = s.replace(d_old, d_new, 1)

# 4) the point where the object is torn down while still owning a dma_buf.
e_old = """void
drm_gem_object_release(struct drm_gem_object *obj)
{
	WARN_ON(obj->dma_buf);
"""
e_new = """void
drm_gem_object_release(struct drm_gem_object *obj)
{
	if (obj->dma_buf)
		pr_err("hwsgem: RELEASE obj=%px comm=%s pid=%d hc=%d refs=%d dbuf=%px attach=%px filp=%px\\n",
		       obj, current->comm, task_pid_nr(current), obj->handle_count,
		       kref_read(&obj->refcount), obj->dma_buf, obj->import_attach, obj->filp);
	WARN_ON(obj->dma_buf);
"""
assert e_old in s
s = s.replace(e_old, e_new, 1)

p.write_text(s)
print('patched', p)

# 5) prime import: log the newly created/cached object and its handle.
q = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/drm_prime.c')
t = q.read_text()
f_old = """	if (obj->dma_buf) {
		WARN_ON(obj->dma_buf != dma_buf);
	} else {
		obj->dma_buf = dma_buf;
		get_dma_buf(dma_buf);
	}
"""
f_new = f_old + """	pr_err("hwsgem: import obj=%px comm=%s pid=%d hc=%d refs=%d dbuf=%px attach=%px\\n",
	       obj, current->comm, task_pid_nr(current), obj->handle_count,
	       kref_read(&obj->refcount), obj->dma_buf, obj->import_attach);
"""
assert f_old in t
t = t.replace(f_old, f_new, 1)
q.write_text(t)
print('patched', q)
