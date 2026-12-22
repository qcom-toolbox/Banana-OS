#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# The system's programs built with mlibc (coreutils, findutils, sed, grep,
# diffutils, gawk, bash), each run as scripts use them: its output against
# what it should be. tools/test_mlibc_vm.py runs it: "smoke: N ok, 0 failed".
ok=0 bad=0
D=${TMPDIR:-/tmp}/mlibc-smoke.$$
rm -rf "$D"; mkdir -p "$D" && cd "$D" || exit 1
t() {  # t name expected command...
    name=$1 want=$2; shift 2
    got=$("$@" 2>&1); rc=$?
    if [ "$got" = "$want" ] && [ $rc = 0 ]; then ok=$((ok + 1)); else
        bad=$((bad + 1)); printf 'FAIL %s: rc %s, got [%s] wanted [%s]\n' "$name" "$rc" "$got" "$want"; fi
}
printf 'b 2\na 10\nc 1\na 10\n' > in.txt
head -c 3000 /dev/zero > z.bin
t tail+2     'a 10 c 1 a 10'  sh -c 'tail -n +2 in.txt | tr "\n" " " | sed "s/ $//"'
t tail-1     'a 10'           tail -n 1 in.txt
t tail-c     '10'             sh -c 'tail -c 3 in.txt | tr -d "\n "; echo; true'
t head       'b 2'            head -n 1 in.txt
t cut        '2 10 1 10'      sh -c 'cut -d" " -f2 in.txt | tr "\n" " " | sed "s/ $//"'
t sort-n     '1 2 10 10'      sh -c 'cut -d" " -f2 in.txt | sort -n | tr "\n" " " | sed "s/ $//"'
t sort-u     'a 10 b 2 c 1'   sh -c 'sort -u in.txt | tr "\n" " " | sed "s/ $//"'
t uniq-c     '2 a 10'         sh -c 'sort in.txt | uniq -c | head -1 | tr -s " " | sed "s/^ //"'
t wc         '4 8 18'         sh -c 'wc in.txt | tr -s " " | sed "s/^ //; s/ in.txt//"'
t wc-c       '3000'           sh -c 'wc -c < z.bin'
t od         '0000000 000000' sh -c 'od -An -to2 -N2 z.bin | tr -s " " | sed "s/^ //" | sed "s/^/0000000 /"'
t sha256     '5a81483d96b0bc15ad19af7f5a662e14b275729fbc05579b18513e7f550016b1' sh -c 'printf "banana\n" | sha256sum | cut -c1-64'
t md5        'd41d8cd98f00b204e9800998ecf8427e' sh -c 'printf "" | md5sum | cut -c1-32'
t base64     'YmFuYW5h'       sh -c 'printf banana | base64'
t seq        '1 2 3'          sh -c 'seq 3 | tr "\n" " " | sed "s/ $//"'
t expr       '42'             expr 40 + 2
t printf     '0x2a 3.50'      printf '%#x %.2f' 42 3.5
t tr         'BANANA'         sh -c 'echo banana | tr a-z A-Z'
t fold       'ban ana'        sh -c 'echo banana | fold -w3 | tr "\n" " " | sed "s/ $//"'
t paste      'a-1 b-2'        sh -c 'printf "a\nb\n" > p1; printf "1\n2\n" > p2; paste -d- p1 p2 | tr "\n" " " | sed "s/ $//"'
t join       'a x 1'          sh -c 'printf "a x\n" > j1; printf "a 1\n" > j2; join j1 j2'
t comm       'b'              sh -c 'printf "a\nb\n" > c1; printf "a\n" > c2; comm -23 c1 c2'
t tac        'a 10 c 1 a 10 b 2' sh -c 'tac in.txt | tr "\n" " " | sed "s/ $//"'
t nl         '1 b 2'          sh -c 'nl -w1 -s" " in.txt | head -1'
t split      'xaa xab'        sh -c 'split -l 2 in.txt && ls xa* | tr "\n" " " | sed "s/ $//"'
t dd         '3000'           sh -c 'dd if=z.bin of=z2.bin bs=1000 2>/dev/null && stat -c %s z2.bin'
t cp-r       'f'              sh -c 'mkdir -p s/t && touch s/t/f && cp -r s s2 && ls s2/t'
t mv         'moved'          sh -c 'echo moved > m1 && mv m1 m2 && cat m2'
t ln-s       'in.txt'         sh -c 'ln -s in.txt l && readlink l'
t realpath   "$D/in.txt"      realpath l
t mktemp     'yes'            sh -c 'f=$(mktemp) && [ -f "$f" ] && rm "$f" && echo yes'
t touch-d    '2020-01-02'     sh -c 'touch -d 2020-01-02 td && date -r td +%F'
t date       '1970-01-01'     date -u -d @0 +%F
t chmod      '-rwx------'     sh -c 'touch cm && chmod 700 cm && ls -l cm | cut -c1-10'
t du         'ok'             sh -c 'du -s . >/dev/null && echo ok'
t df         'ok'             sh -c 'df / | tail -n +2 | grep -q / && echo ok'
t env        'BAR=1'          sh -c 'env -i BAR=1 env'
t id         'ok'             sh -c 'id -u >/dev/null && id -un >/dev/null && echo ok'
t uname      'Banana OS'      uname -o
t nproc      'ok'             sh -c '[ "$(nproc)" -ge 1 ] && echo ok'
t timeout    '124'            sh -c 'timeout 0.2 sleep 3; echo $?'
t tee        'x x'            sh -c 'echo x | tee t1 | tr "\n" " "; cat t1'
t ls-R       'ok'             sh -c 'ls -lR s >/dev/null && echo ok'
t find       './s/t/f'        sh -c 'find ./s -type f'
t find-exec  'f'              sh -c 'find s -type f -exec basename {} \;'
t xargs      'f'              sh -c 'find s -type f | xargs -n1 basename'
t sed        'b-2'            sh -c 'sed -n "1s/ /-/p" in.txt'
t sed-i      'B 2'            sh -c 'cp in.txt si && sed -i "s/^b/B/" si && head -1 si'
t grep       '2'              grep -c '^a' in.txt
t grep-r     's/t/f:hit'      sh -c 'echo hit > s/t/f && grep -r hit s'
t diff       '1c1'            sh -c 'echo a > d1; echo b > d2; diff d1 d2 | head -1'
t cmp        'differ'         sh -c 'echo a > d1; echo b > d2; cmp d1 d2 | grep -o differ'
t awk        '23'             sh -c 'awk "{s+=\$2} END {print s}" in.txt'
t awk-printf '010'            awk 'BEGIN { printf "%03d", 10 }'
t bash-arr   '3 c'            bash -c 'a=(a b c); echo ${#a[@]} ${a[2]}'
t bash-sub   'ok'             bash -c 'x=$(echo ok); echo $x'
t bash-pipe  'B 2'            bash -c 'set -o pipefail; head -1 in.txt | tr b B'
# ncurses and its programs (zsh, vim, less, nano, htop, util-linux)
export TERM=xterm-256color
t tput       '80'             sh -c 'COLUMNS=80 tput cols'
t infocmp    'ok'             sh -c 'infocmp xterm-256color | grep -q colors#0x100 && echo ok'
t clear      'ok'             sh -c 'clear | od -c | grep -q 033 && echo ok'
t zsh        '6 c'            zsh -fc 'a=(a b c); print $(( ${#a} * 2 )) $a[3]'
t zsh-glob   'in.txt'         zsh -fc 'print in.(txt|x)'
t less       'b 2'            sh -c 'less -F in.txt | head -1'
t vim-ex     'B 2'            sh -c 'cp in.txt ve && vim -Nu NONE -es -c "1s/b/B/" -c wq ve && head -1 ve'
t nano       'ok'             sh -c 'nano --version | grep -q nano && echo ok'
t htop       'ok'             sh -c 'htop --version | grep -q htop && echo ok'
t cal        'ok'             sh -c 'cal 1 2026 | grep -q January && echo ok'
t dmesg      'ok'             sh -c 'dmesg | grep -q "boot:" && echo ok'
t df         'ok'             sh -c 'df >/dev/null && echo ok'
t lscpu      'ok'             sh -c 'lscpu | grep -q Architecture && echo ok'
# the network and archive programs (openssh, infozip, iputils, pciutils,
# vi, freerdp, neofetch)
t zip        'in.txt'         sh -c 'zip -q z.zip in.txt && rm -f in2 && unzip -Z1 z.zip'
t unzip      'b 2'            sh -c 'unzip -p z.zip in.txt | head -1'
t ssh-keygen 'ok'             sh -c 'ssh-keygen -q -t ed25519 -N "" -f k && grep -q ed25519 k.pub && echo ok'
t ssh-V      'ok'             sh -c 'ssh -V 2>&1 | grep -q OpenSSH && echo ok'
t sftp       '/bin/sh'        sh -c 'echo "ls /bin/sh" | sftp -vvv -b - -D /apps/openssh/sftp-server 2>/dev/null | tail -1 | tr -d " "'
t ping       'ok'             sh -c 'ping -c 1 127.0.0.1 | grep -q "1 received" && echo ok'
t lspci      'ok'             sh -c 'lspci >/dev/null && echo ok'
t vi         'B 2'            sh -c 'cp in.txt vv && printf "1s/b/B/\nw\nq\n" | ex vv >/dev/null 2>&1; head -1 vv'
t xfreerdp   'ok'             sh -c 'xfreerdp --version 2>&1 | grep -qi freerdp && echo ok'
cd / && rm -rf "$D"
echo "smoke: $ok ok, $bad failed"
[ $bad = 0 ]
