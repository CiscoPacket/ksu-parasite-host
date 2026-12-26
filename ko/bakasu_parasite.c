// SPDX-License-Identifier: GPL-2.0
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>

#define KSU_SIGNATURE_INDEX_PARASITE 252
#define PER_USER_RANGE 100000U
#define KSU_PARASITE_MIN_APPID 10000U
#define KSU_PARASITE_MAX_APPID 19999U

#ifndef __nocfi
#define __nocfi __attribute__((no_sanitize("cfi")))
#endif

typedef unsigned long (*kallsyms_lookup_name_t)(const char *name);
typedef void (*ksu_register_manager_t)(u32 uid, u8 signature_index);
typedef void (*ksu_unregister_by_sig_t)(u8 signature_index);
typedef void (*ksu_mark_running_process_t)(void);

static unsigned long kallsyms_lookup_name_fn;
module_param(kallsyms_lookup_name_fn, ulong, 0);
MODULE_PARM_DESC(kallsyms_lookup_name_fn, "Address of kallsyms_lookup_name");

static ksu_register_manager_t fn_ksu_register_manager;
static ksu_unregister_by_sig_t fn_ksu_unregister_by_sig;
static ksu_mark_running_process_t fn_ksu_mark_running_process;

static DEFINE_MUTEX(g_parasite_lock);
static u32 g_parasite_uid;
static bool g_rp_registered;

static __nocfi void call_register_manager(u32 uid, u8 sig_idx)
{
	if (fn_ksu_register_manager)
		fn_ksu_register_manager(uid, sig_idx);
}

static __nocfi void call_unregister_by_sig(u8 sig_idx)
{
	if (fn_ksu_unregister_by_sig)
		fn_ksu_unregister_by_sig(sig_idx);
}

static __nocfi void call_mark_running_process(void)
{
	if (fn_ksu_mark_running_process)
		fn_ksu_mark_running_process();
}

static __nocfi unsigned long lookup_sym(kallsyms_lookup_name_t lookup, const char *name)
{
	return lookup(name);
}

static void restore_work_fn(struct work_struct *work)
{
	u32 uid;

	mutex_lock(&g_parasite_lock);
	uid = READ_ONCE(g_parasite_uid);
	if (uid)
		call_register_manager(uid, KSU_SIGNATURE_INDEX_PARASITE);
	mutex_unlock(&g_parasite_lock);
}

static DECLARE_WORK(g_restore_work, restore_work_fn);

static int track_throne_ret_handler(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	if (READ_ONCE(g_parasite_uid))
		schedule_work(&g_restore_work);
	return 0;
}

static struct kretprobe g_track_throne_rp = {
	.handler = track_throne_ret_handler,
	.maxactive = 8,
};

static int param_uid_set(const char *val, const struct kernel_param *kp)
{
	u32 new_uid = 0;
	u32 appid;
	int ret;

	ret = kstrtou32(val, 10, &new_uid);
	if (ret)
		return ret;

	if (new_uid != 0) {
		appid = new_uid % PER_USER_RANGE;
		if (appid < KSU_PARASITE_MIN_APPID || appid > KSU_PARASITE_MAX_APPID)
			return -EINVAL;
	}

	mutex_lock(&g_parasite_lock);
	call_unregister_by_sig(KSU_SIGNATURE_INDEX_PARASITE);
	WRITE_ONCE(g_parasite_uid, new_uid);
	if (new_uid != 0) {
		call_register_manager(new_uid, KSU_SIGNATURE_INDEX_PARASITE);
		call_mark_running_process();
		pr_info("bakasu_parasite: registered uid=%u\n", new_uid);
	} else {
		call_mark_running_process();
		pr_info("bakasu_parasite: cleared\n");
	}
	mutex_unlock(&g_parasite_lock);
	return 0;
}

static int param_uid_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE, "%u\n", READ_ONCE(g_parasite_uid));
}

static const struct kernel_param_ops g_uid_ops = {
	.set = param_uid_set,
	.get = param_uid_get,
};
module_param_cb(uid, &g_uid_ops, NULL, 0600);
MODULE_PARM_DESC(uid, "Single parasitic manager application UID (0 to clear)");

static int param_status_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE,
			 "uid=%u reg=%d unreg=%d rp=%d mark=%d\n",
			 READ_ONCE(g_parasite_uid),
			 fn_ksu_register_manager ? 1 : 0,
			 fn_ksu_unregister_by_sig ? 1 : 0,
			 g_rp_registered ? 1 : 0,
			 fn_ksu_mark_running_process ? 1 : 0);
}

static const struct kernel_param_ops g_status_ops = {
	.get = param_status_get,
};
module_param_cb(status, &g_status_ops, NULL, 0400);
MODULE_PARM_DESC(status, "Read-only parasitic LKM status");

static int __init bakasu_parasite_init(void)
{
	kallsyms_lookup_name_t lookup;
	unsigned long addr_reg, addr_unreg, addr_mark, addr_track;
	int ret;

	if (!kallsyms_lookup_name_fn) {
		pr_err("bakasu_parasite: kallsyms_lookup_name_fn parameter is required\n");
		return -EINVAL;
	}

	lookup = (kallsyms_lookup_name_t)kallsyms_lookup_name_fn;
	addr_reg = lookup_sym(lookup, "ksu_register_manager");
	addr_unreg = lookup_sym(lookup, "ksu_unregister_manager_by_signature_index");
	addr_mark = lookup_sym(lookup, "ksu_mark_running_process");
	addr_track = lookup_sym(lookup, "do_track_throne");

	if (!addr_reg || !addr_unreg) {
		pr_err("bakasu_parasite: required BakaSU symbols missing (reg=%lx unreg=%lx)\n",
		       addr_reg, addr_unreg);
		return -ENOENT;
	}

	fn_ksu_register_manager = (ksu_register_manager_t)addr_reg;
	fn_ksu_unregister_by_sig = (ksu_unregister_by_sig_t)addr_unreg;
	fn_ksu_mark_running_process = (ksu_mark_running_process_t)addr_mark;

	if (addr_track) {
		g_track_throne_rp.kp.addr = (kprobe_opcode_t *)addr_track;
		ret = register_kretprobe(&g_track_throne_rp);
		if (ret == 0) {
			g_rp_registered = true;
			pr_info("bakasu_parasite: attached kretprobe on do_track_throne\n");
		} else {
			pr_warn("bakasu_parasite: kretprobe on do_track_throne failed: %d\n", ret);
		}
	} else {
		pr_warn("bakasu_parasite: do_track_throne not found; rescan persistence disabled\n");
	}

	pr_info("bakasu_parasite: loaded (reg=1 unreg=1 rp=%d mark=%d)\n",
		g_rp_registered ? 1 : 0, fn_ksu_mark_running_process ? 1 : 0);
	return 0;
}

static void __exit bakasu_parasite_exit(void)
{
	if (g_rp_registered) {
		unregister_kretprobe(&g_track_throne_rp);
		g_rp_registered = false;
	}
	cancel_work_sync(&g_restore_work);

	mutex_lock(&g_parasite_lock);
	if (READ_ONCE(g_parasite_uid)) {
		WRITE_ONCE(g_parasite_uid, 0);
		call_unregister_by_sig(KSU_SIGNATURE_INDEX_PARASITE);
		call_mark_running_process();
	}
	mutex_unlock(&g_parasite_lock);

	pr_info("bakasu_parasite: unloaded\n");
}

module_init(bakasu_parasite_init);
module_exit(bakasu_parasite_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BakaSU");
MODULE_DESCRIPTION("Single-UID parasitic manager bridge for unmodified BakaSU kernels");
