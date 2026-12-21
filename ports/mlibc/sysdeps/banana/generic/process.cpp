// SPDX-License-Identifier: MIT
// Processes (Banana OS's Unix processes, API version 26) and who runs them.
#include "common.hpp"
#include <sched.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <sys/resource.h>
#include <unistd.h>

namespace {

using banana::err;

int ids(pid_t pid, int k, pid_t *out) {
	int v[4];
	int r = __banana->proc_ids(pid, v);
	if (r < 0)
		return err(r, ESRCH);
	*out = v[k];
	return 0;
}

unsigned int cred(int k) {
	unsigned int v[6] = {0, 0, 0, 0, 0, 0};
	if (BANANA_HAS(__banana, proc_cred))
		__banana->proc_cred(BANANA_CRED_GET, v, sizeof(v));
	return v[k];
}

} // namespace

namespace mlibc {

int Sysdeps<Fork>::operator()(pid_t *child) {
	int r = __banana->proc_fork();
	if (r < 0)
		return err(r, EAGAIN);
	*child = r;
	return 0;
}

int Sysdeps<Execve>::operator()(const char *path, char *const argv[], char *const envp[]) {
	int r = __banana->proc_exec(path, argv, envp);
	return err(r, ENOEXEC);
}

int Sysdeps<Waitpid>::operator()(pid_t pid, int *status, int flags, struct rusage *ru, pid_t *ret_pid) {
	int r = __banana->proc_wait(pid, status, flags, ru);
	if (r < 0)
		return err(r, ECHILD);
	*ret_pid = r;
	return 0;
}

int Sysdeps<Kill>::operator()(pid_t pid, int sig) {
	int r = __banana->proc_kill(pid, sig);
	return r < 0 ? err(r, ESRCH) : 0;
}

pid_t Sysdeps<GetPpid>::operator()() {
	pid_t p = 0;
	ids(0, 1, &p);
	return p;
}

int Sysdeps<GetPgid>::operator()(pid_t pid, pid_t *pgid) {
	return ids(pid, 2, pgid);
}

int Sysdeps<GetSid>::operator()(pid_t pid, pid_t *sid) {
	return ids(pid, 3, sid);
}

int Sysdeps<SetPgid>::operator()(pid_t pid, pid_t pgid) {
	int r = __banana->proc_setpgid(pid, pgid);
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<SetSid>::operator()(pid_t *sid) {
	int r = __banana->proc_setsid();
	if (r < 0)
		return err(r, EPERM);
	*sid = r;
	return 0;
}

uid_t Sysdeps<GetUid>::operator()() { return cred(0); }
uid_t Sysdeps<GetEuid>::operator()() { return cred(1); }
gid_t Sysdeps<GetGid>::operator()() { return cred(3); }
gid_t Sysdeps<GetEgid>::operator()() { return cred(4); }

// one group: the process's own (the system has no supplementary groups)
int Sysdeps<GetGroups>::operator()(size_t size, gid_t *list, int *ret) {
	if (size) {
		if (!list)
			return EFAULT;
		list[0] = cred(4);
	}
	*ret = 1;
	return 0;
}

int Sysdeps<GetHostname>::operator()(char *buffer, size_t bufsize) {
	char name[65] = "banana-os";
	int fd = __banana->open("/etc/hostname", BANANA_O_READ);
	if (fd >= 0) {
		long n = __banana->read(fd, name, sizeof(name) - 1);
		__banana->close(fd);
		if (n > 0) {
			name[n] = 0;
			for (long i = 0; i < n; i++)
				if (name[i] == '\n' || name[i] == '\r') { name[i] = 0; break; }
		}
		if (!name[0])
			strcpy(name, "banana-os");
	}
	if (strlen(name) + 1 > bufsize)
		return ENAMETOOLONG;
	strcpy(buffer, name);
	return 0;
}

int Sysdeps<GetEntropy>::operator()(void *buffer, size_t length) {
	auto p = static_cast<unsigned char *>(buffer);
	while (length) {
		unsigned int v = __banana->random();
		size_t n = length < sizeof(v) ? length : sizeof(v);
		memcpy(p, &v, n);
		p += n;
		length -= n;
	}
	return 0;
}

int Sysdeps<Sysconf>::operator()(int num, long *ret) {
	unsigned long long total = 0, avail = 0;
	switch (num) {
	case _SC_NPROCESSORS_ONLN:
	case _SC_NPROCESSORS_CONF:
		*ret = __banana->cpu_count();
		return 0;
	case _SC_PHYS_PAGES:
		__banana->mem_info(&total, &avail);
		*ret = (long)(total / 4096);
		return 0;
	case _SC_AVPHYS_PAGES:
		__banana->mem_info(&total, &avail);
		*ret = (long)(avail / 4096);
		return 0;
	}
	return EINVAL;                       // (mlibc's own answer)
}

// which cores (the system's sched_affinity): pid 0 the calling thread, this
// process's id its main thread, another process: ESRCH
namespace {
int aff_id(pid_t pid) { return pid == 0 ? -1 : pid == __banana->app_id() ? 0 : -2; }
} // namespace

int Sysdeps<GetAffinity>::operator()(pid_t pid, size_t cpusetsize, cpu_set_t *mask) {
	int id = aff_id(pid);
	if (id < -1)
		return ESRCH;
	unsigned long long m = 0;
	if (BANANA_HAS(__banana, sched_affinity)) {
		int r = __banana->sched_affinity(id, 0, &m);
		if (r < 0)
			return -r;
	} else {
		int n = __banana->cpu_count();
		m = n >= 64 ? ~0ull : (1ull << n) - 1;
	}
	memset(mask, 0, cpusetsize);
	for (int c = 0; c < 64 && (size_t)c < cpusetsize * 8; c++)
		if ((m >> c) & 1)
			reinterpret_cast<unsigned char *>(mask)[c / 8] |= (unsigned char)(1u << (c % 8));
	return 0;
}

int Sysdeps<SetAffinity>::operator()(pid_t pid, size_t cpusetsize, const cpu_set_t *mask) {
	int id = aff_id(pid);
	if (id < -1)
		return ESRCH;
	unsigned long long m = 0;
	for (int c = 0; c < 64 && (size_t)c < cpusetsize * 8; c++)
		if ((reinterpret_cast<const unsigned char *>(mask)[c / 8] >> (c % 8)) & 1)
			m |= 1ull << c;
	if (!BANANA_HAS(__banana, sched_affinity))
		return m ? 0 : EINVAL;
	int r = __banana->sched_affinity(id, 1, &m);
	return r < 0 ? -r : 0;
}

} // namespace mlibc

