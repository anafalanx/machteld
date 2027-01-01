# Check explicit current-runtime claims, not arbitrary version-shaped numbers.
# Root Markdown, docs/**/*.md and examples/**/README.md are strict UTF-8.
# Machteld has one version, a natural number: the product, the Windows file and
# the Tcl package all carry it. Releases before 31 were dotted, 0.51 the last.
# A claim names either form: "machteld 22", "Machteld 0.21". A number joined to
# a word ("22x", "x64") is none.
# "package require machteld 22-" is no claim about the current release. It names
# the lowest number a program was tested with, and stays as it is when the
# number is raised. The current release only has to meet it: 24 meets "22-" and
# "22-26", but not "25-", "22-24", "22" or "-exact machteld 22".
# Named Machteld/runtime claims and version-first root/docs headings are current
# unless enclosed in balanced, standalone history markers:
#   <!-- machteld-version-history: begin -->
#   <!-- machteld-version-history: end -->
# Markers cannot exempt front matter. An inline
#   <!-- machteld-version-current -->
# marks every numeric version on that line as a current-runtime claim; use it
# for otherwise ambiguous bare result values, not mixed dependency/app versions.
# This explicit-claim gate is not a semantic proof of arbitrary Markdown prose.

set ROOT [file dirname [file dirname [file normalize [info script]]]]

proc fail {message} {
    puts stderr "check_version: $message"
    exit 1
}
if {[llength $argv]} {
    if {[llength $argv] != 2 || [lindex $argv 0] ne "--root"} {
        fail "usage: check_version.tcl ?--root checkout?"
    }
    set ROOT [file normalize [lindex $argv 1]]
}

proc slurp {path} {
    set channel [open $path rb]
    try { set bytes [read $channel] } finally { close $channel }
    if {[catch {encoding convertfrom -profile strict utf-8 $bytes} text]} {
        fail "$path is not valid UTF-8"
    }
    return $text
}

proc authored_pages {directory examples} {
    set pages {}
    foreach path [lsort [glob -nocomplain -directory $directory *]] {
        # Refuse rather than silently follow links into an unbounded/outside
        # tree. Authored documentation directories are ordinary source files.
        set type [file type $path]
        if {$type eq "link"} { fail "linked documentation path is unsupported: $path" }
        if {$type eq "directory"} {
            lappend pages {*}[authored_pages $path $examples]
        } elseif {$type eq "file" &&
                [string equal -nocase [file extension $path] .md] &&
                (!$examples || [string equal -nocase [file tail $path] README.md])} {
            lappend pages $path
        }
    }
    return $pages
}

# The header declares the number once. Count every macro with VERSION in its
# name, however it is spaced, so that a second number beside it is refused too.
set header [slurp [file join $ROOT src machteld.h]]
set declarations [regexp -all -inline -line \
    {^[ \t]*#[ \t]*define[ \t]+MACHTELD_\w*VERSION.*$} $header]
if {[llength $declarations] != 1 || ![regexp \
        {^#define[ \t]+MACHTELD_VERSION[ \t]+"([1-9][0-9]*)"[ \t]*\r?$} [lindex $declarations 0] -> current]} {
    fail "src/machteld.h must have one canonical MACHTELD_VERSION and no other version"
}

# The prelude owns the authored package literal.
set prelude [slurp [file join $ROOT tcl machteld.tcl]]
set declarations [regexp -all -inline -line \
    {^[ \t]*variable version ([1-9][0-9]*)[ \t]*\r?$} $prelude]
if {[llength $declarations] != 2} {
    fail "tcl/machteld.tcl must have one canonical version variable"
}
set preludeVersion [lindex $declarations 1]
if {$preludeVersion ne $current} {
    fail "tcl/machteld.tcl declares $preludeVersion but src/machteld.h declares $current"
}
if {[regexp {package\s+require\s+(?:-exact\s+)?machteld\s+[0-9]} $prelude]} {
    fail "tcl/machteld.tcl carries a second literal package version"
}
set pages [lsort [glob -nocomplain -directory $ROOT *.md]]
if {[file join $ROOT README.md] ni $pages} { fail "README.md is missing" }
lappend pages {*}[authored_pages [file join $ROOT docs] 0]
lappend pages {*}[authored_pages [file join $ROOT examples] 1]

# Capture only the version in each expression. Positions are deduplicated when
# a line has more than one matching form. In particular a dependency/app number
# never exempts a separate Machteld claim on the same line. VERSION is a natural
# number or a dotted one of up to three parts, ending where a word would not. A
# suffix such as "-dev" belongs to it, so that "22-dev" does not pass for 22.
set versionToken {([0-9]+(?:\.[0-9]+){0,2}(?:-[[:alpha:]][[:alnum:]]*)?)(?![[:alnum:]_]|\.[0-9])}
proc claimPattern {template} {
    string map [list VERSION $::versionToken] $template
}
set namedPatterns [list \
    [claimPattern {(?:^|[^.[:alnum:]_])machteld[ \t]+(?:version[ \t]+)?[*`]*VERSION}] \
    [claimPattern {\mruntime[ \t]+version[ \t]+[*`]*VERSION}]]
set prosePattern [claimPattern {(?:^[ \t]*(?:[-*>][ \t]+)?|[.!?][ \t]+)version[ \t]+[*`]*VERSION}]
# A heading number followed by "." or ")" ("### 1. Typed JSON") enumerates.
set headingPattern [claimPattern {^[ \t]*#{1,6}[ \t]+(?:v(?:ersion[ \t]+)?)?[*`]*VERSION(?![.)])}]
set allVersions [claimPattern {(?:^|[^[:alnum:]_.])VERSION}]
# What precedes the number in a requirement.
set requirementStart {\mpackage[ \t]+(?:require|present)[ \t]+(-exact[ \t]+)?machteld[ \t]+[*`]*$}
# Whether the current release meets a requirement. Tcl decides, as it does for
# the program itself.
proc met {exact requirement} {
    if {$exact ne {}} { return [expr {$requirement eq $::current}] }
    expr {![catch {package vsatisfies $::current $requirement} yes] && $yes}
}
set problems {}
set requirements 0
set claims 0
set historicalClaims 0
set roadmapCurrent 0
set beginMarker {<!-- machteld-version-history: begin -->}
set endMarker {<!-- machteld-version-history: end -->}
set currentMarker {<!-- machteld-version-current -->}

foreach page $pages {
    set relative [string range $page [expr {[string length $ROOT] + 1}] end]
    set example [string match examples/* $relative]
    set inHistory 0
    set frontMatter 0
    set fenceChar {}
    set fenceWidth 0
    set line 0
    foreach row [split [slurp $page] \n] {
        incr line
        set row [string trimright $row \r]
        if {$line == 1} { set row [string trimleft $row \ufeff] }
        if {$line == 1 && $row eq "---"} {
            set frontMatter 1
            continue
        }
        if {$frontMatter && $row eq "---"} {
            set frontMatter 0
            continue
        }
        if {!$frontMatter && [regexp {^[ \t]{0,3}(`{3,}|~{3,})(.*)$} $row -> fence tail]} {
            if {$fenceChar eq {}} {
                set fenceChar [string index $fence 0]
                set fenceWidth [string length $fence]
                continue
            } elseif {[string index $fence 0] eq $fenceChar &&
                    [string length $fence] >= $fenceWidth && [string trim $tail] eq {}} {
                set fenceChar {}
                continue
            }
        }
        # In a fenced example, a manifest's `version 1.0` belongs to its app; a
        # Machteld version or requirement there is still checked. Annotation
        # examples inside fences are inert, like other code text.
        set markedCurrent [expr {$fenceChar eq {} && [string first $currentMarker $row] >= 0}]
        if {$fenceChar eq {} && [regexp -nocase {<!--[ \t]*machteld-version-} $row]} {
            if {$frontMatter} { fail "$relative:$line version annotations are forbidden in front matter" }
            set annotation [string trim $row]
            if {$annotation eq $beginMarker} {
                if {$inHistory} { fail "$relative:$line nested version history" }
                set inHistory $line
                continue
            } elseif {$annotation eq $endMarker} {
                if {!$inHistory} { fail "$relative:$line unmatched version history end" }
                set inHistory 0
                continue
            } else {
                set remainder [string map [list $currentMarker {}] $row]
                if {[regexp -nocase {<!--[ \t]*machteld-version-} $remainder] ||
                        [string first $currentMarker $row] == -1 ||
                        [regexp -all {<!-- machteld-version-current -->} $row] != 1} {
                    fail "$relative:$line malformed version annotation"
                }
                if {$inHistory} { fail "$relative:$line current annotation inside version history" }
            }
        }

        set found {}
        set patterns $namedPatterns
        if {$fenceChar eq {}} {
            lappend patterns $prosePattern
            if {!$example} { lappend patterns $headingPattern }
        }
        if {$markedCurrent} {
            set patterns [list $allVersions]
        }
        foreach pattern $patterns {
            foreach {whole range} [regexp -nocase -all -inline -indices $pattern $row] {
                lassign $range start end
                dict set found $start [string range $row $start $end]
            }
        }
        if {$markedCurrent && ![dict size $found]} {
            fail "$relative:$line current annotation has no version"
        }
        if {$inHistory} {
            incr historicalClaims [dict size $found]
            continue
        }
        if {$relative eq "docs/roadmap.md" && $fenceChar eq {} &&
                [regexp -nocase $headingPattern $row -> headingVersion] &&
                $headingVersion eq $current} {
            set roadmapCurrent 1
        }
        dict for {position version} $found {
            # A dotted number has no place in a requirement: it stays a claim.
            if {!$markedCurrent && [regexp {^[1-9][0-9]*$} $version] &&
                    [regexp -nocase $requirementStart [string range $row 0 $position-1] -> exact]} {
                incr requirements
                regexp {^[0-9.-]+} [string range $row $position end] requirement
                set requirement [string trimright $requirement .]
                if {![met $exact $requirement]} {
                    if {$exact ne {}} { set requirement "exactly $requirement" }
                    lappend problems "$relative:$line requires $requirement, which $current does not meet"
                }
                continue
            }
            incr claims
            if {$version ne $current} {
                lappend problems "$relative:$line claims $version"
            }
        }
    }
    if {$inHistory} { fail "$relative:$inHistory unterminated version history" }
    if {$frontMatter} { fail "$relative has unterminated front matter" }
}
if {[llength $problems]} {
    fail "stale current-runtime claims (current is $current):\n  [join $problems "\n  "]"
}
if {!$roadmapCurrent} {
    fail "docs/roadmap.md has no current-version heading outside history for $current"
}
puts "check_version: $claims claims agree with src/machteld.h ($current), which meets $requirements requirements; $historicalClaims historical claims retained; prelude and roadmap agree"
