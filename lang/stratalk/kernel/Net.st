"Net.st: the network and the machines of a LAN, from Stratalk. Sockets
 go through StrataOS's network server, net (os/spec/net.toml: NetServer
 has every op, raw; these are the friendlier words): names and pings
 (Net), TCP (TcpSocket) and UDP (UdpSocket). A LAN is a switch's
 (tools/strata-switch.c: make lan, make wlan, the play page's machines):
 Lan asks it who is on it, and a Machine of it runs a program there
 through `on` and the machines' swarms (os/progs/on.s,
 os/servers/swarm.s): its output comes back as a String, or the program
 is only started there (in a new window when that machine runs ws).
 Lan everywhere: 'ps' does it on every other machine at once."

Object subclass: #Net slots: ''.
"Names, addresses and pings, on the class side: resolve: (RESOLVE:
 NAME.lan for a machine of the LAN, else DNS), ping: (an echo request:
 microseconds, or nil), addressOf: (an address from a dotted quad, a name
 or an Integer) and quad: (the other way). An address is IPv4 in an
 Integer, a.b.c.d = a<<24 | b<<16 | c<<8 | d. No instances.
 (Net quad: 167772162) >>> '10.0.0.2'"

Object subclass: #Socket slots: 'id'.
"One of net's sockets, by its id (a small number; net has 4, TCP and UDP
 together, and closes a process's when it ends). close gives it back.
 TcpSocket and UdpSocket are the kinds."

Socket subclass: #TcpSocket slots: ''.
"A TCP connection (connect:port:, or accept of a listening one, listen:):
 nextPutAll: sends a String, next reads what has come (at most 1 KiB;
 '' once the other end has closed), upToEnd all of it until then, close
 ends it (the data sent goes first). Errors are signalled with net's
 result (-1 refused or reset, -4 no network server, -6 no free socket,
 -7 port in use, -8 no answer)."

Socket subclass: #UdpSocket slots: ''.
"A UDP socket (UdpSocket open: any port; on: a port): send:to:port: one
 datagram (at most 1472 bytes), receive the next ({payload. address.
 port}; waits), receiveWithin: the same or nil after that many
 milliseconds."

Object subclass: #Lan slots: ''.
"This machine's LAN, a switch's (10.0.0.62 answers 'members' on UDP port
 8766, as the program `lan` asks): members (a Machine each), others (all
 but this one), here (this one), and everywhere: cmd, which runs cmd on
 every other machine and answers a Dictionary of each one's name and
 output; everywhere:do: hands each to a block as it comes;
 startEverywhere: only starts it on each (Machine start:). No instances."

Object subclass: #Machine slots: 'name address here'.
"A machine of the LAN: its name (NAME.lan), its address, and whether it is
 this one. run: cmd runs cmd there and answers its output, a String
 (`on NAME cmd`; its exit status: status:); start: only starts it there
 and answers whether it did (`on -c NAME cmd`: in a new window of its
 screen when it runs ws, else its output on its console). Both need swarm
 on both machines and the far one's /etc/exports to name swarm.
 (Machine named: 'beta') printString >>> 'beta'"

"---- Net -------------------------------------------------------------------"
Net class >> quad: anInteger [
    "Answers the dotted quad of an address.
     (Net quad: 167772223) >>> '10.0.0.63'"
    | s | s := WriteStream on: String new.
    #(24 16 8 0) doWithIndex: [:sh :i |
        i > 1 ifTrue: [s nextPut: $.].
        s print: ((anInteger bitShift: sh negated) bitAnd: 255)].
    ^s contents ]
Net class >> parseQuad: aString [
    "Answers the address a dotted quad names, or nil when aString is not
     one.
     (Net parseQuad: '10.0.0.62') >>> 167772222"
    | parts n |
    parts := aString substrings: '.'.
    parts size = 4 ifFalse: [^nil].
    n := 0.
    parts do: [:p | | v |
        (p notEmpty and: [p allSatisfy: [:c | c isDigit]]) ifFalse: [^nil].
        v := p asInteger. v > 255 ifTrue: [^nil].
        n := (n bitShift: 8) + v].
    ^n ]
Net class >> resolve: aName [
    "Answers the first address of aName (net RESOLVE: a name without a dot
     is a machine of the LAN, NAME.lan; others through DNS); signals an
     Error when there is none."
    | r |
    r := NetServer default resolve: (Dictionary new at: 'the name' put: aName; at: 'length' put: aName size; yourself).
    r result < 0 ifTrue: [^self error: 'no address for ', aName, ' (', r result printString, ')'].
    ^r result ]
Net class >> addressOf: aHost [
    "Answers the address of aHost: an Integer (itself), a dotted quad, or a
     name (resolve:)."
    | q |
    aHost isString ifFalse: [^aHost].
    q := self parseQuad: aHost.
    ^q ifNil: [self resolve: aHost] ]
Net class >> ping: aHost [
    "Answers the round trip of an echo request to aHost in microseconds,
     or nil when no answer came within a second (net PING)."
    | r |
    r := NetServer default ping: (Dictionary new at: 'handle' put: (self addressOf: aHost); yourself).
    ^r result < 0 ifTrue: [nil] ifFalse: [r result] ]
Net class >> check: aReply doing: aString [
    "Answers aReply's result, or signals an Error saying what failed and
     net's result when it is below zero."
    aReply result < 0 ifTrue: [^self error: aString, ': ', aReply result printString].
    ^aReply result ]

"---- sockets ---------------------------------------------------------------"
Socket class >> id: n [
    "Answers a socket of the id net gave."
    ^self new setId: n ]
Socket >> setId: n [
    "Sets the id; answers the receiver."
    id := n ]
Socket >> id [
    "Answers net's id for the socket."
    ^id ]
Socket >> close [
    "Gives the socket back to net (TCP: the data sent goes first, then
     FIN). Answers the receiver."
    NetServer default close: (Dictionary new at: 'handle' put: id; yourself) ]
Socket >> printOn: aStream [
    "Writes the kind and the id."
    aStream nextPutAll: self class name; nextPutAll: ' #'; print: id ]

TcpSocket class >> connect: aHost port: aPort [
    "Answers a connection to aHost (a name, a dotted quad or an address) at
     aPort, once it is established (net CONNECT)."
    | r |
    r := NetServer default opConnect: (Dictionary new at: 'handle' put: (Net addressOf: aHost); at: 'length' put: aPort; yourself).
    ^self id: (Net check: r doing: 'connect') ]
TcpSocket class >> listen: aPort [
    "Answers a socket listening on aPort (net LISTEN); accept takes its
     connections."
    ^self id: (Net check: (NetServer default listen: (Dictionary new at: 'handle' put: aPort; yourself)) doing: 'listen') ]
TcpSocket >> accept [
    "Answers the next connection to this listening socket (waits for one:
     net ACCEPT)."
    ^TcpSocket id: (Net check: (NetServer default accept: (Dictionary new at: 'handle' put: id; yourself)) doing: 'accept') ]
TcpSocket >> next [
    "Answers what has arrived, a String of at most 1 KiB (waits for some);
     '' once the other end has closed (net READ)."
    | r n |
    r := NetServer default read: (Dictionary new at: 'handle' put: id; at: 'length' put: 1024; yourself).
    n := Net check: r doing: 'read'.
    ^(r data copyFrom: 1 to: n) asString ]
TcpSocket >> upToEnd [
    "Answers all that arrives until the other end closes, a String."
    | s part |
    s := WriteStream on: String new.
    [(part := self next) isEmpty] whileFalse: [s nextPutAll: part].
    ^s contents ]
TcpSocket >> nextPutAll: aString [
    "Sends aString, 1 KiB per WRITE, all of it. Answers the receiver."
    | b at |
    b := aString asByteArray. at := 1.
    [at <= b size] whileTrue: [ | part r |
        part := b copyFrom: at to: (at + 1023 min: b size).
        r := NetServer default write: (Dictionary new at: 'handle' put: id; at: 'the bytes to send' put: part; at: 'length' put: part size; yourself).
        at := at + (Net check: r doing: 'write')] ]
TcpSocket >> shutdown [
    "Sends no more (FIN); reading goes on. Answers the receiver."
    NetServer default close: (Dictionary new at: 'handle' put: id; at: 'mode' put: 1; yourself) ]

UdpSocket class >> open [
    "Answers a UDP socket on any free port (net UDP)."
    ^self on: 0 ]
UdpSocket class >> on: aPort [
    "Answers a UDP socket on aPort (0: any free one)."
    ^self id: (Net check: (NetServer default udp: (Dictionary new at: 'handle' put: aPort; yourself)) doing: 'udp') ]
UdpSocket >> send: aString to: aHost port: aPort [
    "Sends one datagram (at most 1472 bytes of aString) to aHost at aPort
     (net SENDTO). Answers the payload's bytes sent."
    | p |
    p := aString asByteArray. p size > 1472 ifTrue: [p := p copyFrom: 1 to: 1472].
    ^Net check: (NetServer default sendto: (Dictionary new at: 'handle' put: id;
        at: 'address' put: (Net addressOf: aHost); at: 'port' put: aPort; at: 'payload' put: p; yourself)) doing: 'sendto' ]
UdpSocket >> receiveWaiting: wait [
    "Answers {payload. address. port} of the next datagram, or nil when
     none has come and wait is false (net RECVFROM, mode bit 0)."
    | r n |
    r := NetServer default recvfrom: (Dictionary new at: 'handle' put: id; at: 'length' put: 1472;
        at: 'mode' put: (wait ifTrue: [0] ifFalse: [1]); yourself).
    r result = -3 ifTrue: [^nil].
    n := Net check: r doing: 'recvfrom'.
    ^Array with: (r data copyFrom: 17 to: 16 + n) asString with: (r u64At: 0) with: (r u64At: 8) ]
UdpSocket >> receive [
    "Answers {payload. address. port} of the next datagram (waits for one)."
    ^self receiveWaiting: true ]
UdpSocket >> receiveWithin: ms [
    "Answers {payload. address. port} of a datagram that comes within ms
     milliseconds, or nil."
    | until d |
    until := Smalltalk milliseconds + ms.
    [(d := self receiveWaiting: false) isNil and: [Smalltalk milliseconds < until]] whileTrue.
    ^d ]

"---- the LAN ---------------------------------------------------------------"
Lan class >> members [
    "Answers the LAN's machines, a Machine each, as the switch lists them
     (10.0.0.62, UDP port 8766: 'members'); signals an Error when no switch
     answers within a second (not a switch's LAN)."
    | sock d |
    sock := UdpSocket open.
    [sock send: 'members' to: 167772222 port: 8766.
     d := sock receiveWithin: 1000] ensure: [sock close].
    d ifNil: [^self error: 'no switch answered (not a switch''s LAN)'].
    ^((d at: 1) lines reject: [:l | l trimBoth isEmpty]) collect: [:l | Machine fromLine: l] ]
Lan class >> others [
    "Answers the LAN's machines but this one."
    ^self members reject: [:m | m isHere] ]
Lan class >> here [
    "Answers this machine, as the switch knows it."
    ^self members detect: [:m | m isHere] ]
Lan class >> everywhere: aCommand do: aBlock [
    "Runs aCommand on every other machine of the LAN, one after another,
     and hands aBlock each Machine and its output as it comes. Answers
     the receiver."
    self others do: [:m | aBlock value: m value: (m run: aCommand)] ]
Lan class >> everywhere: aCommand [
    "Answers a Dictionary of every other machine's name and aCommand's
     output there (run: on each, one after another)."
    | d |
    d := Dictionary new.
    self everywhere: aCommand do: [:m :out | d at: m name put: out].
    ^d ]
Lan class >> startEverywhere: aCommand [
    "Starts aCommand on every other machine (start:: a new window under
     ws, else its console) and answers a Dictionary of each name and
     whether it started."
    | d |
    d := Dictionary new.
    self others do: [:m | d at: m name put: (m start: aCommand)].
    ^d ]
Lan class >> run: aCommandLine [
    "Answers {status. output}: aCommandLine run here as a child (proc
     SPAWN), its output and errors into a pipe, read until it ends, and
     its exit status (WAIT). No input."
    | p rid wid pid out r st |
    p := Net check: PipeServer default pipe doing: 'pipe'.
    rid := p bitAnd: 255. wid := (p bitShift: -8) bitAnd: 255.
    pid := (ProcServer default spawn: (Dictionary new
        at: 'thread count' put: 0;
        at: 'descriptor of the child''s handle 0' put: -1;
        at: 'descriptor of the child''s handle 1' put: (4 bitShift: 32) + wid;
        at: 'descriptor of the child''s handle 2' put: (4 bitShift: 32) + wid;
        at: 'the command' put: aCommandLine; at: 'length' put: aCommandLine size; yourself)) result.
    PipeServer default close: (Dictionary new at: 'handle' put: wid; yourself).
    pid <= 0 ifTrue: [
        PipeServer default close: (Dictionary new at: 'handle' put: rid; yourself).
        ^self error: 'cannot start ', aCommandLine, ': ', pid printString].
    out := WriteStream on: String new.
    [r := PipeServer default read: (Dictionary new at: 'handle' put: rid; at: 'length' put: 1024; yourself).
     r result > 0] whileTrue: [out nextPutAll: (r data copyFrom: 1 to: r result) asString].
    PipeServer default close: (Dictionary new at: 'handle' put: rid; yourself).
    st := (ProcServer default wait: (Dictionary new at: 'handle' put: pid; yourself)) result.
    ^Array with: st with: out contents ]

"---- a machine of it --------------------------------------------------------"
Machine class >> named: aName [
    "Answers the machine of the LAN named aName (its address is asked
     for when needed)."
    ^self new setName: aName address: nil here: false ]
Machine class >> fromLine: aLine [
    "Answers the machine of one line of the switch's list: '10.0.0.N
     NAME.lan', ' (this machine)' after this one's.
     (Machine fromLine: '10.0.0.2 beta.lan') name >>> 'beta'"
    | w host |
    w := aLine substrings.
    host := w at: 2.
    (host endsWith: '.lan') ifTrue: [host := host copyFrom: 1 to: host size - 4].
    ^self new setName: host address: (Net parseQuad: w first) here: (aLine includesSubstring: '(this machine)') ]
Machine >> setName: aName address: anAddress here: aBoolean [
    "Sets the three; answers the receiver."
    name := aName. address := anAddress. here := aBoolean ]
Machine >> name [
    "Answers the machine's name (without .lan)."
    ^name ]
Machine >> address [
    "Answers its address (resolved the first time it is asked for)."
    ^address ifNil: [address := Net resolve: name] ]
Machine >> isHere [
    "Answers whether it is this machine."
    ^here == true ]
Machine >> ping [
    "Answers an echo request's round trip to it in microseconds, or nil."
    ^Net ping: self address ]
Machine >> run: aCommand [
    "Answers aCommand's output there, a String: `on NAME aCommand` here,
     whose output is the far program's (and `on: ...` when it could not
     run there)."
    ^(Lan run: 'on ', name, ' ', aCommand) at: 2 ]
Machine >> status: aCommand [
    "Answers {exit status. output} of aCommand run there (the status as
     `on` gives it: the far program's code, 130 killed, 1 not run)."
    ^Lan run: 'on ', name, ' ', aCommand ]
Machine >> start: aCommand [
    "Starts aCommand there and does not wait (`on -c NAME aCommand`): in a
     new window of its screen when it runs ws, else with its output on
     its console. Answers whether it started."
    ^((Lan run: 'on -c ', name, ' ', aCommand) at: 1) = 0 ]
Machine >> printOn: aStream [
    "Writes the name, and '(here)' for this machine.
     (Machine named: 'beta') printString >>> 'beta'"
    aStream nextPutAll: name.
    self isHere ifTrue: [aStream nextPutAll: ' (here)'] ]
