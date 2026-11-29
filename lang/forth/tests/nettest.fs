\ Strata Forth under StrataOS: the network words, over loopback (no link needed).
\ Fed to `forth < nettest.fs` by tests/run-os.sh; expected output: tests/net.out.
\ ---- at the prompt each word loads net.fs (or udp.fs) for one command
s" 10.0.0.1" str>ip h.  s" 1.2.3" str>ip .  s" 1.2.3.256" str>ip .  s" 1.2.3.4.5" str>ip .
$7f000001 .ip  $0a000102 ip>str type
$7f000001 ping 0> .
[defined] tcp-listen .  [defined] net.fs .
\ ---- for good: TCP within one process (a connection is established before it is accepted)
require udp  [defined] tcp-listen .  [defined] udp-open .  [defined] net.fs .
variable lsn  variable cli  variable srv  create buf 64 allot
7000 tcp-listen dup lsn ! 0> .  7000 tcp-listen .
$7f000001 7000 tcp-connect dup cli ! 0> .
lsn @ tcp-accept dup srv ! 0> .
s" hello, strata" cli @ sock-write .
buf 64 srv @ sock-read buf swap type
srv @ sock-peer 49151 > . .ip
s" and back" srv @ sock-write .  srv @ sock-close
buf 64 cli @ sock-read buf swap type  buf 64 cli @ sock-read .
cli @ sock-close  lsn @ sock-close
$7f000001 7001 tcp-connect .
\ ---- UDP
0 udp-open dup cli ! 0> .  7001 udp-open dup srv ! 0> .
s" a datagram" $7f000001 7001 cli @ udp-send .
buf 64 srv @ udp-recv 49151 > . .ip buf swap type
cli @ sock-close  srv @ sock-close
\ ---- many sockets at once (net has 255 for the machine): 100 UDP, a listener and 20 connections
create us 100 cells allot  create cs 20 cells allot  create ss 20 cells allot
: u# ( i -- a ) cells us + ;  : c# ( i -- a ) cells cs + ;  : s# ( i -- a ) cells ss + ;
: opened ( a n -- f ) -1 swap 0 do over i cells + @ 0> and loop nip ;
: udp-all 100 0 do 7100 i + udp-open i u# ! loop ;
udp-all us 100 opened .
s" to the hundredth" $7f000001 7199 0 u# @ udp-send .
buf 64 99 u# @ udp-recv 7100 = . .ip buf swap type
7300 tcp-listen dup lsn ! 0> .
: connect-all 20 0 do $7f000001 7300 tcp-connect i c# ! loop ;
: accept-all 20 0 do lsn @ tcp-accept i s# ! loop ;
connect-all accept-all cs 20 opened . ss 20 opened .
: in-use ( -- n ) 0 0 begin 0 0 op-net-stat net 0 max + stat-next dup 0= until drop ;
0 0 0 op-net-stat net .  stat-next .  in-use .   \ a page of 124, the next from 125; 141 and one in TIME-WAIT
19 c# @ 124 > .  19 c# @ sock-peer 7300 = . .ip   \ a socket past the first page, found in the second
: send-all 20 0 do i buf c! buf 1 i c# @ sock-write drop loop ;
: echo-all 20 0 do buf 64 i s# @ sock-read buf swap i s# @ sock-write drop loop ;
: check-all ( -- f ) -1 20 0 do buf 64 i c# @ sock-read 1 = buf c@ i = and and loop ;
send-all echo-all check-all .
: fill-up ( -- n ) 0 begin 0 udp-open 0> while 1+ repeat ;
fill-up .  0 udp-open .   \ the rest of the 255, and the one in TIME-WAIT; then none: -6
: close-all 100 0 do i u# @ sock-close loop  20 0 do i c# @ sock-close i s# @ sock-close loop ;
close-all lsn @ sock-close
bye
