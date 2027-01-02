# Explicit public contract for commands implemented in C.
#
# This is authored metadata, not a source-code parser.  tools/genmanifest.tcl
# verifies that its command set is exactly the set registered by src/*.c and
# emits the packaged `set ::machteld::MANIFEST` assignment.

namespace eval ::machteld::manifest {}

# Internal commands are registered for cooperation with the Tcl prelude, but
# are intentionally absent from the public manifest.
set ::machteld::manifest::private {AppDataRoot BrowserPeer BrowserStart BrowserStartupOwner DirectoryStage EntryCheck EventLoops LogFile PayloadRoot Publish PublishBytes ScopeChildren StampIdentity TokenNumber ValidateIdentity WrapTemplate}

set ::machteld::manifest::native {
    surface {
        kind c domain SURFACE codes {device format limit shader size} options {-driver -height -scale -width}
        doc machteld/command/surface
        subcommands {
            d2d {options {-driver -height -scale -width} doc machteld/command/surface#d2d}
            d3d {options {-driver -height -width} doc machteld/command/surface#d3d}
        }
    }
    audio {
        kind c domain AUDIO codes {device format limit oserror state unavailable unsupported} options {}
        doc machteld/command/audio
        subcommands {
            decoder  {options {} doc machteld/command/audio#decoder}
            output   {options {} doc machteld/command/audio#output}
            playlist {options {} doc machteld/command/audio#playlist}
            demux    {options {} doc machteld/command/audio#demux}
        }
        limits {compressed_buffer_bytes 262144 playlist_bytes 1048576 segment_bytes 16777216}
    }
    canon {
        kind c domain DIRS codes {badvalue busy dangling denied notfound oserror} options {}
        doc machteld/command/canon
        returns {file kind links path volume}
    }
    child {
        kind c domain CHILD
        doc machteld/command/child
        codes {badvalue hung launch nohandle notfound oserror timeout usage}
        options {-arg0 -breakaway -channels -class -console -cpu -desktop -dir -env -mem -onexit -source -stdin -timeout -title -window}
        subcommands {
            start {options {-arg0 -breakaway -channels -console -cpu -desktop -dir -env -mem -onexit -stdin -timeout -window} doc machteld/command/child#start}
            photo {options {-class -source -timeout -title} doc machteld/command/child#photo}
            present {options {-class} returns {cloaked foreground iconic onScreen status visible} doc machteld/command/child#present}
            wait  {options -timeout returns {err exit out pid status truncated} doc machteld/command/child#wait}
            shutdown {options {} returns {stdin windows} doc machteld/command/child#shutdown}
            kill  {options {} doc machteld/command/child#kill}
            info  {options {} doc machteld/command/child#info}
            list  {options {} doc machteld/command/child#list}
            close {options {} doc machteld/command/child#close}
        }
    }
    desktop {
        kind c domain DESKTOP codes {badvalue noassociation notfound oserror usage} options {}
        doc machteld/command/desktop
        subcommands {
            windows {options {} doc machteld/command/desktop#windows}
            activate {options {} returns {foreground requested} doc machteld/command/desktop#activate}
            open {options {} doc machteld/command/desktop#open}
            apps {options {} doc machteld/command/desktop#apps}
            launch {options {} doc machteld/command/desktop#launch}
            icon {options {} doc machteld/command/desktop#icon}
            drop {options {} doc machteld/command/desktop#drop}
        }
    }
    clipboard {
        kind c domain CLIPBOARD codes {usage} options {} qualified_only 1
        doc machteld/command/clipboard
        subcommands {
            owned {options {} doc machteld/command/clipboard#owned}
        }
    }
    detach {
        kind c domain DETACH codes {badvalue launch notfound oserror usage}
        doc machteld/command/detach
        options {-arg0 -dir -env}
    }
    dirs {
        kind c domain DIRS codes {badvalue busy denied notfound oserror usage}
        doc machteld/command/dirs
        options {-depth -prune}
        returns {depthlimited dirs errors links maxdepth paths pruned root}
    }
    graphviz {
        kind c domain GRAPHVIZ codes {input layout usage} options {}
        doc machteld/command/graphviz
        subcommands {
            layout {options {} returns {edges nodes origin size} doc machteld/command/graphviz#layout}
            xdot   {options {} doc machteld/command/graphviz#xdot}
        }
    }
    intervals {
        kind c domain INTERVALS codes {input memory usage} options {-pairs}
        doc machteld/command/intervals
        subcommands {
            gaps {options {-pairs} doc machteld/command/intervals#gaps}
        }
    }
    hash {
        kind c domain HASH codes {badvalue nohandle notfound oserror usage}
        doc machteld/command/hash
        options -binary
        subcommands {
            sum        {options -binary doc machteld/command/hash#sum}
            file       {options -binary doc machteld/command/hash#file}
            hmac       {options -binary doc machteld/command/hash#hmac}
            start      {options {} doc machteld/command/hash#start}
            update     {options {} doc machteld/command/hash#update}
            final      {options -binary doc machteld/command/hash#final}
            list       {options {} doc machteld/command/hash#list}
            algorithms {options {} doc machteld/command/hash#algorithms}
            random     {options {} doc machteld/command/hash#random}
        }
    }
    http {
        kind c domain HTTP
        doc machteld/command/http
        codes {badvalue certificate closed oserror redirect refused timeout tls toobig unknownhost unreachable usage}
        limits {redirects 10 stream_buffer_bytes 65536}
        options {-agent -body -deadline -headers -maxbody -method -redirect -signin -timeout -type}
        subcommands {
            get  {options {-agent -deadline -headers -maxbody -redirect -signin -timeout} doc machteld/command/http#get}
            post {options {-agent -deadline -headers -maxbody -redirect -signin -timeout -type} doc machteld/command/http#post}
            stream {options {-agent -body -deadline -headers -maxbody -method -redirect -signin -timeout -type} doc machteld/command/http#stream}
        }
        returns {body bytes headers rawheaders status url}
    }
    json {
        kind c domain JSON codes {absent depth limit parse strict type usage}
        options {-dict -list -maxbytes -plain -typed}
        doc machteld/command/json
        subcommands {
            decode {options {-maxbytes -typed} doc machteld/command/json#decode}
            encode {options {-dict -list -plain} doc machteld/command/json#encode}
            value  {options {} doc machteld/command/json#value}
            type   {options {} doc machteld/command/json#type}
            unwrap {options {} doc machteld/command/json#unwrap}
            get    {options {} doc machteld/command/json#get}
            exists {options {} doc machteld/command/json#exists}
            children {options {} doc machteld/command/json#children}
        }
    }
    links {
        kind c domain DIRS codes {badvalue busy denied notfound oserror usage}
        doc machteld/command/links
        options {-depth -hardlinks -prune}
        returns {depthlimited dirs entered errors files links maxdepth multilinked pruned root}
    }
    lock {
        kind c domain LOCK codes {badvalue nohandle oserror usage} options {}
        doc machteld/command/lock
        subcommands {
            try {options {} doc machteld/command/lock#try}
            release {options {} doc machteld/command/lock#release}
        }
    }
    mtps {
        kind c domain MTPS codes {badvalue denied notfound oserror usage}
        doc machteld/command/mtps
        options -tree
        subcommands {
            list {options {} doc machteld/command/mtps#list}
            info {options {} returns {access cpu exe mem name pid ppid private started threads} doc machteld/command/mtps#info}
            kill {options -tree returns {killed failed} doc machteld/command/mtps#kill}
        }
    }
    pty {
        kind c domain PTY
        doc machteld/command/pty
        codes {badvalue launch limit nohandle notfound oserror usage}
        options {-arg0 -breakaway -cpu -dir -env -mem -timeout -winsize}
        subcommands {
            spawn {options {-arg0 -breakaway -cpu -dir -env -mem -winsize} doc machteld/command/pty#spawn}
            send  {options {} doc machteld/command/pty#send}
            read  {options -timeout doc machteld/command/pty#read}
            resize {options {} doc machteld/command/pty#resize}
            close {options {} doc machteld/command/pty#close}
            list  {options {} doc machteld/command/pty#list}
            info  {options {} returns {exit pending pid running token winsize} doc machteld/command/pty#info}
        }
    }
    run {
        kind c domain RUN codes {badvalue launch limit notfound oserror usage}
        doc machteld/command/run
        options {-arg0 -breakaway -console -cpu -desktop -dir -env -inherit -mem -onerr -onout -stdin -timeout -truncate -wait}
        returns {err exit out pid status truncated}
        limits {capture_bytes_per_stream 1048576 callback_line_bytes 16777216 pump_bytes_per_stream 65536}
    }
    store {
        kind c domain STORE codes {badvalue busy denied notfound notopen oserror sqlite} options {}
        doc machteld/command/store
        subcommands {
            open {options {} doc machteld/command/store#open}
            put {options {} doc machteld/command/store#put}
            get {options {} doc machteld/command/store#get}
            keys {options {} doc machteld/command/store#keys}
            del {options {} doc machteld/command/store#del}
            close {options {} doc machteld/command/store#close}
            version {options {} doc machteld/command/store#version}
        }
    }
    wait {
        kind c domain WAIT codes {nohandle oserror usage} options -any
        doc machteld/command/wait
    }
    watch {
        kind c domain WATCH codes {badvalue denied nohandle notfound oserror usage}
        doc machteld/command/watch
        options {-raw -recursive -timeout}
        subcommands {
            start {options -recursive doc machteld/command/watch#start}
            read  {options {-raw -timeout} doc machteld/command/watch#read}
            close {options {} doc machteld/command/watch#close}
            list  {options {} doc machteld/command/watch#list}
            info  {options {} returns {armed directory dropped failed pending recursive token win32} doc machteld/command/watch#info}
        }
    }
}
