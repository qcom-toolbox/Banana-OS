#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU bash 5.2 for Banana OS (64-bit: it needs fork), with its own readline:
#     ports/bash/build.sh <output.bpk>
# makes the package bash, whose program is also /bin/bash and /bin/sh
# (bin= in its manifest, kernel/pkg.c), with /apps/bash/bashrc (a prompt,
# colours). Built with ports/port.sh.
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"

port_fetch bash 5.2.37 9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff \
    https://ftp.gnu.org/gnu/bash/bash-5.2.37.tar.gz https://ftpmirror.gnu.org/bash/bash-5.2.37.tar.gz

# GCC 14 rejects Bash's undeclared legacy bcopy calls in its glob matcher.
# memmove has the same overlap-safe behavior and is declared by the SDK.
python3 - "$SRC/lib/glob/sm_loop.c" "$SRC/lib/glob/smatch.c" "$SRC/lib/termcap/tparam.c" "$SRC/execute_cmd.c" <<'PY'
from pathlib import Path
import sys
for name in sys.argv[1:]:
    p = Path(name)
    s = p.read_text()
    s = s.replace("bcopy (p + 1, ccname, (close - p - 1) * sizeof (CHAR))",
                  "memmove (ccname, p + 1, (close - p - 1) * sizeof (CHAR))")
    s = s.replace("bcopy (p, cc, p1 - p)", "memmove (cc, p, p1 - p)")
    if p.name == "tparam.c" and "#include <unistd.h>" not in s:
        s = "#include <unistd.h> /* write, for GCC 14 */\n" + s
    if p.name == "execute_cmd.c" and "Banana OS: unreadable is not a script" not in s:
        needle = "  if (sample_len == 0)\n"
        assert s.count(needle) == 1
        s = s.replace(needle,
            "  /* Banana OS: unreadable is not a script. A failed probe must not\n"
            "     skip binary detection and feed executable bytes to the parser. */\n"
            "  if (sample_len < 0)\n"
            "    {\n"
            "      file_error (command);\n"
            "      return (EX_NOEXEC);\n"
            "    }\n\n" + needle)
    p.write_text(s)
PY
python3 "$PORT_DIR/../../tools/test_bash_exec.py" "$SRC"

# what configure cannot find out by running a program (cross-compiling),
# as it is on Banana OS
bash_cv_getcwd_malloc=yes          # getcwd(NULL, 0) allocates (no lib/sh/getcwd.c)
ac_cv_func_strcoll_works=yes       # (without it é came before a in `echo *`)
bash_cv_dev_fd=standard            # /dev/fd/N: process substitution <(...)
bash_cv_dev_stdin=present
bash_cv_sys_named_pipes=missing
bash_cv_job_control_missing=present
bash_cv_wcontinued_broken=no
bash_cv_func_sigsetjmp=present
bash_cv_must_reinstall_sighandlers=no
bash_cv_sys_siglist=no
bash_cv_under_sys_siglist=no
bash_cv_opendir_not_robust=no
bash_cv_printf_a_format=yes
bash_cv_func_snprintf=yes
bash_cv_func_vsnprintf=yes
bash_cv_ulimit_maxfds=no
bash_cv_unusable_rtsigs=no
bash_cv_pgrp_pipe=no
bash_cv_wexitstatus_offset=8
bash_cv_dup2_broken=no
bash_cv_fnmatch_equiv_fallback=no
PORT_ENV=$(set | sed -n 's/^\(bash_cv_[a-z_0-9]*\|ac_cv_func_[a-z_0-9]*\)=.*/\1/p')

# every interactive bash reads /apps/bash/bashrc first (this package's)
grep -q '^#define SYS_BASHRC "/apps/bash/bashrc"' "$SRC/config-top.h" ||
    printf '\n/* Banana OS (ports/bash/build.sh) */\n#define SYS_BASHRC "/apps/bash/bashrc"\n' >> "$SRC/config-top.h"

# notify_of_job_status: SIGCHLD blocked while it prints the jobs, always -
# with SIGTTOU at its default when bash started (bash -i run by a program),
# it only counts a SIGCHLD that comes meanwhile and never takes it later:
# a job that stopped or ended right then stayed "Running" (signals come at
# a system call's return here: the write printing "[1] pid")
sed -i 's/^  if (old_ttou != 0)$/  if (1)  \/\* Banana OS: SIGCHLD always blocked here \*\//' "$SRC/jobs.c"

# readline's rl_getc: a ^C between its look at the signals and its wait for a
# key was only seen at the next key. Two holes: a signal taken at the top of
# the loop is passed on to bash, whose hook (it goes back to the prompt) ran
# only after an interrupted wait; and one that came after that look did not
# end the wait. Now the hook runs there too, and the signals are held back
# from the look to pselect, which lets them in as it begins to wait. (Not
# with a timeout set: its handler leaves by longjmp, the mask with it.)
python3 - "$SRC/lib/readline/input.c" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
s = p.read_text()
if "Banana OS: held back" not in s:
    def one(old, new):
        global s
        assert s.count(old) == 1, old
        s = s.replace(old, new)
    one("""      RL_CHECK_SIGNALS ();

      /* We know at this point that _rl_caught_signal == 0 */
""", """      RL_CHECK_SIGNALS ();
      if (rl_signal_event_hook)
	(*rl_signal_event_hook) ();

      /* Banana OS: held back until pselect waits (ports/bash/build.sh) */
      {
	unsigned int ts, tu;
	held = rl_timeout_remaining (&ts, &tu) < 0;
      }
      if (held)
	{
	  sigfillset (&all_set);
	  sigprocmask (SIG_BLOCK, &all_set, &held_set);
	  if (_rl_caught_signal)
	    {
	      sigprocmask (SIG_SETMASK, &held_set, (sigset_t *)NULL);
	      continue;
	    }
	}
""")
    one("""  sigset_t empty_set;
  fd_set readfds;
#endif

  fd = fileno (stream);
""", """  sigset_t empty_set, all_set, held_set;
  fd_set readfds;
#endif
  int held, held_errno;

  fd = fileno (stream);
""")
    one("""      if (result == 0)
        _rl_timeout_handle ();		/* check the timeout */
""", """      if (held)
	{
	  held_errno = errno;
	  sigprocmask (SIG_SETMASK, &held_set, (sigset_t *)NULL);
	  errno = held_errno;
	}
      if (result == 0)
        _rl_timeout_handle ();		/* check the timeout */
""")
    p.write_text(s)
PY

port_configure --without-bash-malloc --disable-nls --enable-job-control --with-installed-readline=no \
    --without-curses --prefix=/usr --bindir=/bin
# $OSTYPE, $MACHTYPE and what --version says: this system's name (configure
# has the nearest one that its config.sub knows, linux-musl)
if grep -q "^OS = linux" Makefile; then
    sed -i "s/^OS = .*/OS = banana/; s/^MACHTYPE = .*/MACHTYPE = x86_64-pc-banana/" Makefile
    rm -f ./*.o builtins/*.o
fi
# (bash's Makefile makes pathnames.h twice at once under -j: once first)
make pathnames.h >/dev/null
port_make bash

port_package "$OUT" name=bash "title=GNU Bash" version=$PORT_VER type=console \
    "description=The GNU Bourne Again shell - /bin/bash and /bin/sh" "author=Free Software Foundation" \
    "category=Developer Tools" bin=bash,sh -- bash "bashrc=$PORT_DIR/bashrc"
