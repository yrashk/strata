\ =============================================================================
\ lan.fs: this machine's LAN, and a command on every other machine of it
\ =============================================================================
\
\ A disk file, loaded on demand like net.fs (the first time the interpreter
\ meets one of these words):
\
\   lan-members ( -- a u )   the switch's list of the LAN: a line
\                            "10.0.0.N NAME.lan" each, this machine's with
\                            " (this machine)" after it (as `lan` prints it)
\   everywhere CMD...        CMD on every other machine of the LAN, one after
\                            another, its output here under a line "--- NAME"
\                            (`on NAME CMD`: everywhere ps, everywhere cores)
\   everywhere& CMD...       CMD started on every other machine and not waited
\                            for (`on -c NAME CMD`): in a new window of its
\                            screen when it runs ws, else with its output on
\                            its console (everywhere& nav); a line each says
\                            whether it started
\
\ The switch (tools/strata-switch.c) is 10.0.0.62 and answers "members" on
\ UDP port 8766, all of the LAN in one datagram (60 machines: 1114 bytes).
\ Each command is a child, `on` (os/progs/on.s), through proc's
\ SPAWN and WAIT: both ends need `swarm` (os/servers/swarm.s; the LAN disks
\ start it), and the far machine's /etc/exports must name swarm.

require udp
inline-limit @  4 inline-limit !                \ code space is scarce: primitives are called

$0a00003e constant switch-ip                    \ 10.0.0.62
8766 constant switch-port
1472 constant /dgram                            \ the most a datagram holds (net's limit; 60 machines: 1114)
create members /dgram allot                     \ the switch's answer

: recv-nb ( sock -- n )                         \ a datagram into members if one has come, else -3
  /dgram 1 op-recvfrom net  dup 0> if           \ (moved in two parts: mbuf holds 1 KiB)
    dup 1008 min >r  /udp-head r@ msg@ members r@ move
    dup r@ > if  /udp-head r@ + over r@ - msg@  members r@ +  2 pick r@ - move  then
    rdrop  then ;
variable lsock                                  \ (not on the return stack: DO keeps its loop there)
: lan-members ( -- a u )                        \ asked of the switch; a second for its answer
  0 udp-open  dup 0< abort" lan: no UDP socket"  lsock !
  s" members" switch-ip switch-port lsock @ udp-send drop
  0  20 0 do  drop  lsock @ recv-nb  dup -3 <> if leave then  50 ms  loop
  lsock @ sock-close
  dup 0> 0= abort" lan: no switch answered (not a switch's LAN)"
  members swap ;

\ ---- a child: `on ...`, its output and errors on our console, no input -------------
5 constant op-spawn   6 constant op-wait        \ proc's (os/spec/proc.toml)
create spawn-rec  0 , -1 , $300000000 , $300000000 , 320 allot  \ threads, handles 0..2, the line
variable #line
: +line ( a u -- ) 300 #line @ - min  tuck  spawn-rec 4 cells + #line @ + swap move  #line +! ;
: run-line ( -- status|err )                    \ SPAWN it, WAIT for it: its exit status
  spawn-rec 4 cells #line @ + >msg  0 #line @ 0 op-spawn 1 (msg)
  dup 0> 0= if exit then  0 0 op-wait 1 (msg) ;

\ ---- everywhere -------------------------------------------------------------------------
variable cmd-a  variable cmd-u  variable there   \ the command; there: -c (started, not waited for)
: one ( line u -- )                             \ a member: the command on it, unless it is us
  dup 0= if 2drop exit then
  2dup + 1- c@ [char] ) = if 2drop exit then    \ "... (this machine)"
  bl split 2drop  [char] . split 2swap 2drop    ( name u )
  0 #line !  s" on " +line  there @ if s" -c " +line then
  2dup +line  s"  " +line  cmd-a @ cmd-u @ +line
  there @ if
    run-line >r type r> if ." : not started" else ." : started" then cr
  else
    ." --- " type cr  run-line drop
  then ;
: (everywhere) ( there "cmd" -- )
  there !  0 parse  dup 0= abort" usage: everywhere CMD [ARGS...]"  cmd-u ! cmd-a !
  lan-members  begin dup while 10 split one repeat 2drop ;
: everywhere ( "cmd" -- ) 0 (everywhere) ;      \ on every other machine, its output here
: everywhere& ( "cmd" -- ) 1 (everywhere) ;     \ started on every other machine

inline-limit !                                  \ inlining as it was
create lan.fs                                   \ REQUIRE looks for this name: the file is loaded
