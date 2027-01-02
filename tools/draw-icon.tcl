# tools/draw-icon.tcl -- draws src/machteld.ico, the icon of machteld.exe and
# of every wrapped program that brings none: a plain window.
#
#     tclsh90s.exe tools/draw-icon.tcl OUTPUT.ico
#
# The drawing is described once, in sixteenths of the icon's side, and drawn
# for each size on whole pixels, so that it is as sharp at 16 as at 256. The
# sizes are those Windows asks for at 100 to 400 percent. The gate draws the
# icon again and compares it with the tracked file.

if {[llength $argv] != 1} {
    puts stderr "usage: draw-icon.tcl OUTPUT.ico"
    exit 2
}

set frame {52 73 94}
set paper {248 250 252}
set line {188 199 210}
set accent {58 125 190}

# The part of the pixel at x y that a rectangle with round corners covers.
proc covered {x y left top right bottom radius} {
    set dx [expr {max($left + $radius - $x - 0.5, $x + 0.5 - $right + $radius)}]
    set dy [expr {max($top + $radius - $y - 0.5, $y + 0.5 - $bottom + $radius)}]
    set outside [expr {$dx > 0 && $dy > 0 ? hypot($dx, $dy) : max($dx, $dy)}]
    expr {min(1.0, max(0.0, 0.5 + $radius - $outside))}
}

# The shapes for one size, from back to front: {color left top right bottom
# radius}. Small icons leave out what would be a smudge.
proc shapes {side} {
    global frame paper line accent
    set at [list apply {{side sixteenths} {expr {round($side * $sixteenths / 16.0)}}} $side]
    set left [{*}$at 1]
    set top [{*}$at 2]
    set right [expr {$side - $left}]
    set bottom [expr {$side - $top}]
    set border [expr {max(1, [{*}$at 0.7])}]
    set bar [{*}$at 3]
    set round [expr {$side / 11.0}]
    set shapes [list \
        [list $frame $left $top $right $bottom $round] \
        [list $paper [expr {$left + $border}] [expr {$top + $bar}] [expr {$right - $border}] [expr {$bottom - $border}] \
            [expr {max(0.0, $round - $border)}]] \
        [list $paper [expr {$left + $border}] [expr {$top + $bar}] [expr {$right - $border}] [expr {$top + 2 * $bar}] 0]]
    # Three lines of text in the middle of the paper, the first one marked.
    set height [{*}$at 1]
    set step [expr {$height + [{*}$at 1.2]}]
    set y [expr {$top + $bar + ($bottom - $border - $top - $bar - 2 * $step - $height) / 2}]
    foreach {to color} [list 9 $accent 12.5 $line 11 $line] {
        lappend shapes [list $color [{*}$at 3.5] $y [{*}$at $to] [expr {$y + $height}] [expr {$side < 32 ? 0 : $height / 2.0}]]
        incr y $step
    }
    if {$side >= 32} {
        set dot [{*}$at 0.9]
        set y [expr {$top + ($bar - $dot + 1) / 2}]
        set x [expr {$right - 2 * $dot}]
        foreach step {1 2} {
            lappend shapes [list $line $x $y [expr {$x + $dot}] [expr {$y + $dot}] [expr {$dot / 2.0}]]
            incr x [expr {-$dot - [{*}$at 0.5]}]
        }
    }
    return $shapes
}

# Rows of pixels from top to bottom, each a list of {red green blue alpha}.
proc draw {side} {
    set shapes [shapes $side]
    set rows {}
    for {set y 0} {$y < $side} {incr y} {
        set row {}
        for {set x 0} {$x < $side} {incr x} {
            lassign {0 0 0 0.0} red green blue alpha
            foreach shape $shapes {
                lassign $shape color left top right bottom radius
                if {$x + 1 < $left || $x > $right || $y + 1 < $top || $y > $bottom} continue
                set part [covered $x $y $left $top $right $bottom $radius]
                if {$part == 0} continue
                set total [expr {$part + $alpha * (1 - $part)}]
                lassign $color r g b
                set red [expr {($r * $part + $red * $alpha * (1 - $part)) / $total}]
                set green [expr {($g * $part + $green * $alpha * (1 - $part)) / $total}]
                set blue [expr {($b * $part + $blue * $alpha * (1 - $part)) / $total}]
                set alpha $total
            }
            lappend row [list [expr {round($red)}] [expr {round($green)}] [expr {round($blue)}] [expr {round(255 * $alpha)}]]
        }
        lappend rows $row
    }
    return $rows
}

# A Windows bitmap without its file header, as icons hold it: rows from the
# bottom up, then one bit for every pixel that is not drawn.
proc bitmap {side rows} {
    set data [binary format iiissiiiiii 40 $side [expr {2 * $side}] 1 32 0 0 0 0 0 0]
    set mask {}
    foreach row [lreverse $rows] {
        set bits {}
        foreach pixel $row {
            lassign $pixel red green blue alpha
            append data [binary format cccc $blue $green $red $alpha]
            append bits [expr {$alpha == 0}]
        }
        append mask [binary format B[expr {($side + 31) / 32 * 32}] $bits]
    }
    return $data$mask
}

proc chunk {kind data} {
    string cat [binary format I [string length $data]] $kind $data [binary format I [zlib crc32 $kind$data]]
}
proc png {side rows} {
    set lines {}
    foreach row $rows {
        append lines \0
        foreach pixel $row {append lines [binary format cccc {*}$pixel]}
    }
    string cat [binary decode hex 89504e470d0a1a0a] [chunk IHDR [binary format IIccccc $side $side 8 6 0 0 0]] \
        [chunk IDAT [zlib compress $lines 9]] [chunk IEND {}]
}

set directory {}
set images {}
set sizes {16 20 24 32 40 48 64 256}
set offset [expr {6 + 16 * [llength $sizes]}]
foreach side $sizes {
    set rows [draw $side]
    set image [expr {$side == 256 ? [png $side $rows] : [bitmap $side $rows]}]
    append directory [binary format ccccssii [expr {$side % 256}] [expr {$side % 256}] 0 0 1 32 [string length $image] $offset]
    append images $image
    incr offset [string length $image]
}
set channel [open [lindex $argv 0] wb]
puts -nonewline $channel [binary format sss 0 1 [llength $sizes]]$directory$images
close $channel
