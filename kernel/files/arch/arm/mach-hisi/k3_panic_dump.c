// SPDX-License-Identifier: GPL-2.0
/*
 * hws10101u panic bottom line.
 *
 * 这块板的 panic 路径（PANIC_TIMEOUT=0）会开着中断原地空转，USB 中断
 * 还会继续产生日志把屏幕上的 segfault/panic 行刷走。这里把两样关键
 * 信息固定在屏幕底部：
 *   1. kmsg 尾巴（panic 时由 kmsg_dump 回调拷贝，含 segfault 行）；
 *   2. hi3620 USB PHY 序列的寄存器现场（hi3620.c 填充）。
 * 一个 2 秒周期定时器在 panic 循环里反复打印它们；非 panic 时静默。
 */
#include <asm/ptrace.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kmsg_dump.h>
#include <linux/kthread.h>
#include <linux/mm.h>
#include <linux/notifier.h>
#include <linux/printk.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/task_stack.h>
#include <linux/sched/signal.h>
#include <linux/string.h>
#include <linux/timer.h>

#define K3_TAIL_SIZE	8192

static char k3_tail[K3_TAIL_SIZE];
static size_t k3_tail_len;
static bool k3_tail_ready;
static struct timer_list k3_dump_timer;

/* Filled by drivers/usb/dwc2/hi3620.c at PHY-sequencing time. */
u32 k3_usb_diag_tries;
u32 k3_usb_diag_status;
u32 k3_usb_diag_sctrl40;
u32 k3_usb_diag_pctrl[6];
bool k3_usb_diag_valid;

static void k3_tail_dump(struct kmsg_dumper *dumper, enum kmsg_dump_reason reason)
{
	size_t len = 0;

	if (reason != KMSG_DUMP_PANIC)
		return;

	if (kmsg_dump_get_buffer(dumper, false, k3_tail,
				 K3_TAIL_SIZE - 1, &len)) {
		k3_tail[len] = '\0';
		k3_tail_len = len;
		k3_tail_ready = true;
	}
}

static struct kmsg_dumper k3_dumper = {
	.dump = k3_tail_dump,
	.max_reason = KMSG_DUMP_PANIC,
};

/* The full oops dump exceeds any console: print only the lines that
 * identify the fault (header, PC/LR, registers, code) plus the panic
 * line. Everything else is on the serial console anyway. */
static const char *const k3_grep[] = {
	"Internal error", "PC is at", "LR is at",
	"pc :", "sp :", "ip :", "fp :",
	"r10:", "r9 :", "r8 :", "r7 :", "r6 :", "r5 :", "r4 :",
	"r3 :", "r2 :", "r1 :", "r0 :", "Flags:", "Code:",
	"Kernel panic", "init fatal", "epq -EAGAIN",
};

static bool k3_line_has(const char *s, size_t n, const char *pat)
{
	size_t m = strlen(pat);

	if (m > n)
		return false;
	for (; m <= n; s++, n--)
		if (!memcmp(s, pat, m))
			return true;
	return false;
}

static void k3_print_block(const char *tag, const char *buf, size_t len)
{
	char line[400];
	size_t start = 0;

	while (start < len) {
		size_t end = start;
		size_t n;
		bool keep = false;
		unsigned int g;

		while (end < len && buf[end] != '\n')
			end++;
		n = end - start;
		if (n > sizeof(line) - strlen(tag) - 8)
			n = sizeof(line) - strlen(tag) - 8;
		for (g = 0; g < ARRAY_SIZE(k3_grep); g++) {
			if (k3_line_has(buf + start, n, k3_grep[g])) {
				keep = true;
				break;
			}
		}
		if (keep) {
			memcpy(line, tag, strlen(tag));
			memcpy(line + strlen(tag), buf + start, n);
			line[strlen(tag) + n] = '\0';
			pr_emerg("%s\n", line);
		}
		start = end + 1;
	}
}

/* cmdline flag k3pid1watch: periodically report PID 1's state and wchan so a
 * silent userspace hang (init blocked in a syscall that produces no log) can
 * be located over the serial console without any shell on the device. */
static bool k3_pid1_watch;
static int __init k3_pid1_watch_setup(char *s)
{
	k3_pid1_watch = true;
	return 1;
}
__setup("k3pid1watch", k3_pid1_watch_setup);

/* Dump PID 1's user stack so the pause() CALLER (which hold site) can be
 * identified from the saved return addresses. Runs in a kthread because
 * access_process_vm may sleep. */
static int k3_pid1_watcher(void *unused)
{
	unsigned long words[64];
	int i;

	while (!kthread_should_stop()) {
		struct task_struct *p;

	if (k3_pid1_watch) {
		rcu_read_lock();
		/* hws10101u: list every "init" process — the serial relay is a fork
		 * of PID1 sharing its comm; seeing it here (with a live wchan)
		 * proves the relay survived. No second entry = relay dead. */
		{
			struct task_struct *q;
			int hws_init_count = 0;
			for_each_process(q) {
				if (!strcmp(q->comm, "init")) {
					pr_emerg("hws10101u: init-proc pid=%d tgid=%d state=%ld wchan=%ps\n",
						 q->pid, q->tgid, READ_ONCE(q->state),
						 (void *)get_wchan(q));
					hws_init_count++;
				}
			}
			if (hws_init_count == 0)
				pr_emerg("hws10101u: init-proc LIST EMPTY\n");
		}
		p = find_task_by_vpid(1);
		if (p) {
				struct pt_regs *regs = task_pt_regs(p);
				unsigned long sp = regs->ARM_sp;
				long state = READ_ONCE(p->state);

				pr_emerg("hws10101u: pid1 state=%ld wchan=%ps usr_pc=%08lx usr_sp=%08lx\n",
					 state, (void *)get_wchan(p), regs->ARM_pc, sp);
				if (!state || (state & TASK_DEAD)) {
					rcu_read_unlock();
					goto sleep;
				}
				for (i = 0; i < 64; i++) {
					if (access_process_vm(p, sp + i * 4, &words[i],
							      sizeof(long), FOLL_FORCE) !=
					    sizeof(long))
						break;
				}
				rcu_read_unlock();
				for (i = 0; i < 64; i += 4)
					pr_emerg("hws10101u: stk+%02x %08lx %08lx %08lx %08lx\n",
						 i * 4, words[i], words[i + 1],
						 words[i + 2], words[i + 3]);
				goto sleep;
			}
			pr_emerg("hws10101u: pid1 GONE\n");
			rcu_read_unlock();
		}
sleep:
		msleep_interruptible(5000);
	}
	return 0;
}

static void k3_panic_dump_timer(struct timer_list *unused)
{
	/* Stay silent unless a panic actually dumped a tail: repeating the
	 * diagnostics during normal operation just drowns the screen. */
	if (!k3_tail_ready)
		goto out;
	pr_emerg("hws10101u: ==== PANIC TAIL (kmsg tail) ====");
	k3_print_block("T| ", k3_tail, k3_tail_len);
	pr_emerg("hws10101u: ==== PANIC TAIL END ====");
	if (k3_usb_diag_valid) {
		pr_emerg("hws10101u: usb diag tries=%u status=%08x sctrl40=%08x",
			 k3_usb_diag_tries, k3_usb_diag_status,
			 k3_usb_diag_sctrl40);
		pr_emerg("hws10101u: pctrl 00=%08x 38=%08x 3c=%08x 40=%08x 44=%08x 1f4=%08x",
			 k3_usb_diag_pctrl[0], k3_usb_diag_pctrl[1],
			 k3_usb_diag_pctrl[2], k3_usb_diag_pctrl[3],
			 k3_usb_diag_pctrl[4], k3_usb_diag_pctrl[5]);
	}
out:
	mod_timer(&k3_dump_timer, jiffies + 2 * HZ);
}

static int __init k3_panic_dump_init(void)
{
	kmsg_dump_register(&k3_dumper);
	timer_setup(&k3_dump_timer, k3_panic_dump_timer, 0);
	mod_timer(&k3_dump_timer, jiffies + 2 * HZ);
	if (k3_pid1_watch)
		kthread_run(k3_pid1_watcher, NULL, "k3pid1watcher");
	return 0;
}
early_initcall(k3_panic_dump_init);
