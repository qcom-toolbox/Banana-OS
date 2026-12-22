/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TERMINAL_TERMCAP_H
#define TERMINAL_TERMCAP_H
/* the termcap entry of xterm-256color, which vt.h emulates: readline and
 * others read $TERMCAP. For the Terminal's shells, the consoles' (apps/init)
 * and the kernel's remote ones (kernel/vcons.c) */
#define TERMCAP_XTERM \
    "xterm-256color|xterm with 256 colors:am:bs:km:mi:ms:xn:ut:co#80:it#8:li#24:Co#256:pa#32767:" \
    "AB=\\E[48;5;%dm:AF=\\E[38;5;%dm:" \
    "AL=\\E[%dL:DC=\\E[%dP:DL=\\E[%dM:DO=\\E[%dB:IC=\\E[%d@:K1=\\EOw:K2=\\EOu:K3=\\EOy:K4=\\EOq:K5=\\EOs:" \
    "LE=\\E[%dD:RI=\\E[%dC:SF=\\E[%dS:SR=\\E[%dT:UP=\\E[%dA:ae=\\E(B:al=\\E[L:as=\\E(0:bl=^G:bt=\\E[Z:" \
    "cd=\\E[J:ce=\\E[K:cl=\\E[H\\E[2J:cm=\\E[%i%d;%dH:cr=\\r:cs=\\E[%i%d;%dr:ct=\\E[3g:dc=\\E[P:dl=\\E[M:" \
    "do=\\n:ec=\\E[%dX:ei=\\E[4l:ho=\\E[H:im=\\E[4h:k1=\\EOP:k2=\\EOQ:k3=\\EOR:k4=\\EOS:k5=\\E[15~:" \
    "k6=\\E[17~:k7=\\E[18~:k8=\\E[19~:k9=\\E[20~:kD=\\E[3~:kI=\\E[2~:kN=\\E[6~:kP=\\E[5~:kb=\\177:" \
    "kd=\\EOB:ke=\\E[?1l\\E>:kh=\\EOH:@7=\\EOF:kl=\\EOD:kr=\\EOC:ks=\\E[?1h\\E=:ku=\\EOA:le=^H:mb=\\E[5m:" \
    "md=\\E[1m:me=\\E[0m:mh=\\E[2m:mr=\\E[7m:nd=\\E[C:nw=\\EE:rc=\\E8:sc=\\E7:se=\\E[27m:sf=\\n:" \
    "so=\\E[7m:sr=\\EM:st=\\EH:ta=^I:te=\\E[?1049l:ti=\\E[?1049h:ue=\\E[24m:up=\\E[A:us=\\E[4m:" \
    "vb=\\E[?5h\\E[?5l:ve=\\E[?12l\\E[?25h:vi=\\E[?25l:vs=\\E[?12;25h:"
#endif
