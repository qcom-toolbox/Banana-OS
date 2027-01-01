# SPDX-License-Identifier: GPL-3.0-or-later
# write and talk between two users of a Banana OS (tools/test_commands_vm.py):
# each has a tmux, whose terminal is theirs. bob's is closed to banana until
# he says mesg y; then a line arrives, and they talk.
B() { doas su - bob -c "$1"; }
see() {         # USER TEXT: what of TEXT is on that one's screen, within 20 s
    for i in $(seq 40); do
        if [ "$1" = bob ]; then B 'tmux -L b capture-pane -p'; else tmux -L a capture-pane -p; fi | grep -o "$2" | head -1 | grep . && return
        sleep 0.5
    done
    echo "no <$2>"
}
doas adduser --no-password bob > /dev/null 2>&1
B 'tmux -L b new -d -x 70 -y 20 bash'
tmux -L a new -d -x 70 -y 20 bash
sleep 2
echo closed | write bob 2>&1 | cut -c1-27
B 'tmux -L b send-keys "mesg y; echo op-\$((40+2))" Enter'
see bob op-42
printf 'bonjour \303\251\033[2J\n' | write bob 2> /dev/null
echo "rc $?"
see bob 'Message from banana@banana-os'
see bob 'bonjour .*'
tmux -L a send-keys 'mesg y; talk bob' Enter
see bob 'answer with:  talk banana'
B 'tmux -L b send-keys "talk banana" Enter'
see bob 'bob above, banana below'
see banana 'banana above, bob below'
tmux -L a send-keys -l 'salut bob'
see bob 'salut bob'
B 'tmux -L b send-keys -l "salut banana"'
see banana 'salut banana'
ls /tmp/talk-* 2> /dev/null | wc -l
tmux -L a send-keys C-d
see bob 'The other one has left'
B 'tmux -L b kill-server'
tmux -L a kill-server
sleep 1
echo late | write bob
doas deluser bob > /dev/null 2>&1
