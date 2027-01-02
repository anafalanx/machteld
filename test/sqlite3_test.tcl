package require machteld

if {$argv eq {--sql-worker}} {
    worker on verifyProfile {path} {
        package require sqlite3
        sqlite3 db $path -foreignkeys 1 -defensive 1
        try {
            return [expr {[db config enable_fkey] && [db config defensive] &&
                [catch {db eval {INSERT INTO child VALUES(999)}}]}]
        } finally {db close}
    }
    worker on compete {path destination barrier name} {
        package require machteld::sqlite
        sqlite3 db $path -readonly 1
        db timeout 10000
        # Rendezvous after both read-only integrity checks. Neither writer can
        # rely on an earlier test for the absence of the final filename.
        proc ::backupRendezvous {directory name cmd op} {
            set f [open [file join $directory $name] {WRONLY CREAT EXCL}]
            close $f
            set until [expr {[clock milliseconds]+30000}]
            while {![file exists [file join $directory A]] || ![file exists [file join $directory B]]} {
                if {[clock milliseconds] >= $until} {error "other backup did not reach publication"}
                after 20
            }
        }
        set hook [list ::backupRendezvous $barrier $name]
        trace add execution ::machteld::Publish enter $hook
        try {
            ::machteld::sqlite::backup db $destination
            return created
        } trap {MACHTELD SQLITE exists} {} {
            return exists
        } finally {
            trace remove execution ::machteld::Publish enter $hook
            db close
        }
    }
    worker serve
    return
}

namespace eval ::sqltest {
    proc check {name condition} {
        if {!$condition} { error "FAIL sqlite3: $name" }
        puts "ok   sqlite3: $name"
    }

    proc inspectAndRead {path} {
        set suffix " /* café \U0001F31F */ SELECT missing FROM does_not_exist"
        set sql {SELECT ?3 AS α, :name, :name, @other, $other, ?, '?90;?' AS literal /* ?77 */}
        set info [db inspect "$sql;$suffix"]
        check "prepared metadata includes SQLite slot names, Unicode column names and exact unprepared tail" [expr {
            [dict get $info statement] && [dict get $info readonly] && [dict get $info explain] == 0 &&
            [dict get $info columns] eq {α :name :name @other {$other} ? literal} &&
            [dict get $info parameters] eq {{} {} ?3 :name @other {$other} {}} &&
            [dict get $info tail] eq $suffix}]
        foreach empty {{} { ; ; -- comment} {/* only a comment */}} {
            set none [db inspect $empty]
            check "empty SQL has no statement, slots, columns or tail" [expr {
                ![dict get $none statement] && ![dict get $none readonly] &&
                [dict get $none explain] == 0 && [dict get $none parameters] eq {} &&
                [dict get $none columns] eq {} && [dict get $none tail] eq {}}]
        }
        db eval {CREATE TEMP TABLE inspected(n)}
        set write [db inspect {INSERT INTO inspected VALUES(?1) RETURNING n;}]
        check "inspection prepares a writable RETURNING statement without changing rows" [expr {
            ![dict get $write readonly] && [dict get $write columns] eq {n} &&
            [db onecolumn {SELECT count(*) FROM inspected}] == 0}]
        check "inspection reports both explain modes" [expr {
            [dict get [db inspect {EXPLAIN SELECT 1}] explain] == 1 &&
            [dict get [db inspect {EXPLAIN QUERY PLAN SELECT 1}] explain] == 2}]
        db authorizer {apply {{action args} {
            expr {$action eq "SQLITE_READ" ? "SQLITE_DENY" : "SQLITE_OK"}
        }}}
        try {
            check "inspection observes the connection authorizer" [expr {
                [catch {db inspect {SELECT n FROM inspected}} msg opts] &&
                [dict get $opts -errorcode] eq {MACHTELD SQLITE inspect}}]
        } finally {db authorizer {}}
        foreach bad [list {SELECT FROM} "SELECT 1\u0000; SELECT 2"] {
            check "malformed SQL and embedded NUL fail inspection" [expr {
                [catch {db inspect $bad} msg opts] && [dict get $opts -errorcode] eq {MACHTELD SQLITE inspect}}]
        }
        sqlite3 ::sqltest::reader $path -readonly 1 -create 0
        try {
            check "readonly reports the actual open mode and rejects an unknown schema" [expr {
                ![db readonly] && ![db readonly temp] && [reader readonly main] &&
                [catch {db readonly bogus} msg opts] && [dict get $opts -errorcode] eq {MACHTELD SQLITE schema}}]
        } finally {reader close}

        set unicode "é\u0000\U0001F31F"
        set bytes [binary decode hex ff800017]
        set bindings [dict create 1 [list text $unicode] 2 [list blob $bytes]]
        set oldNull [db nullvalue]
        db nullvalue legacy-null
        try {
            set cells [db eval -parameters $bindings -typed {
                SELECT NULL, '', X'', -9223372036854775808, 9223372036854775807, 1.25, ?1, ?2
            }]
            check "typed results preserve NULL, bytearrays, Unicode, empty values, int64 limits and real" [expr {
                $cells eq [list null {text {}} {blob {}} {integer -9223372036854775808} \
                    {integer 9223372036854775807} {real 1.25} [list text $unicode] [list blob $bytes]] &&
                [binary encode hex [lindex $cells 7 1]] eq "ff800017" &&
                [db eval {SELECT NULL}] eq "legacy-null"}]
        } finally {db nullvalue $oldNull}
        set named named-value
        set mixed {SELECT ?, ?3, ?, :named, ?3}
        check "mixed anonymous, sparse, repeated and named slots bind on the actual prepared statement" [expr {
            [db eval -typed -parameters {1 {text a} 3 {integer 17} 4 {text z}} $mixed] eq
                {{text a} {integer 17} {text z} {text named-value} {integer 17}} &&
            [db eval -typed -parameters {3 {text next}} $mixed] eq
                {null {text next} null {text named-value} {text next}} &&
            [db eval -typed $mixed] eq {null null null {text named-value} null}}]

        set seen {}
        db eval -typed -asdict {SELECT 1 AS n, NULL AS v UNION ALL SELECT 2, ''} row {
            lappend seen [dict get $row n] [dict get $row v] [lindex [db eval -typed {SELECT X'61'}] 0]
        }
        check "typed dictionary callbacks survive nested queries" [expr {
            $seen eq {{integer 1} null {blob a} {integer 2} {text {}} {blob a}}}]
        db eval -typed -withoutnulls {SELECT NULL AS omitted, '' AS kept} fields {
            check "array callbacks can omit nulls and retain empty text" [expr {
                ![info exists fields(omitted)] && $fields(kept) eq {text {}}}]
        }
        db eval -typed {SELECT 19 AS local UNION ALL SELECT 99} {
            check "scalar callback receives a tagged cell" [expr {$local eq {integer 19}}]
            break
        }
        set visited 0
        check "malformed UTF-8 fails before the row callback and preserves recovery via BLOB" [expr {
            [catch {db eval -typed {SELECT CAST(X'FF80' AS TEXT)} {incr visited}} msg opts] &&
            [dict get $opts -errorcode] eq {MACHTELD SQLITE text} && $visited == 0 &&
            [binary encode hex [lindex [db eval -typed {SELECT CAST(CAST(X'FF80' AS TEXT) AS BLOB)}] 0 1]] eq "ff80"}]
    }

    # The error code of a script that must fail, after what came of it.
    proc failure {script} {
        if {![catch {uplevel 1 $script} message options]} {error "FAIL sqlite3: no error, but: $message"}
        list [dict get $options -errorcode] $message
    }

    proc allRows {} {
        sqlite3 ::sqltest::db :memory:
        try {
            set text "a\u0000b\u00e9\U0001F31F"
            set bytes [binary decode hex 00ff80]
            set bindings [dict create 1 [list text $text] 3 [list blob $bytes]]
            set sql {SELECT 1 AS n, NULL AS n, ?1, ?3, 9223372036854775807, -9223372036854775808, 2.5, ''
                     UNION ALL SELECT 2, 'x', '', X'', 0, -1, -0.5, NULL}
            set rows [db rows -parameters $bindings $sql]
            check "all rows come as lists: equal column names, NULL, NUL in text, blobs and the largest integers" [expr {
                $rows eq [list [list 1 {} $text $bytes 9223372036854775807 -9223372036854775808 2.5 {}] \
                    {2 x {} {} 0 -1 -0.5 {}}] && [string length [lindex $rows 0 2]] == 5}]
            set typed [db rows -typed -parameters $bindings $sql]
            check "typed rows have the cells that eval gives one after the other" [expr {
                $typed eq [list [list {integer 1} null [list text $text] [list blob $bytes] {integer 9223372036854775807} \
                    {integer -9223372036854775808} {real 2.5} {text {}}] \
                    {{integer 2} {text x} {text {}} {blob {}} {integer 0} {integer -1} {real -0.5} null}] &&
                [concat {*}$typed] eq [db eval -typed -parameters $bindings $sql]}]
            set named $text
            db eval {CREATE TABLE kept(v); INSERT INTO kept VALUES($named)}
            check "text that a named variable wrote comes back whole" [expr {
                [db rows {SELECT v FROM kept WHERE v=$named}] eq [list [list $text]] &&
                [db rows -typed {SELECT v FROM kept}] eq [list [list [list text $text]]]}]
            check "every way of reading gives the text behind a NUL" [expr {
                [db eval -parameters $bindings {SELECT ?1}] eq [list $text] && [db onecolumn {SELECT v FROM kept}] eq $text &&
                [db eval {SELECT 'a'||char(0)||'b'}] eq [list "a\u0000b"] && [db onecolumn {SELECT char(0,233)}] eq "\u0000\u00e9"}]
            check "invalid bytes reach plain eval as before" [expr {
                [db eval {SELECT CAST(X'41FF42' AS TEXT)}] eq "A\u00ffB"}]
            db nullvalue none
            check "a plain row shows NULL as the connection is told to, a typed one does not" [expr {
                [db rows {SELECT NULL}] eq {none} && [db rows -typed {SELECT NULL}] eq {null}}]
            db nullvalue {}
            check "no row is an empty list, and several statements add their rows in order" [expr {
                [db rows {SELECT 1 WHERE 0}] eq {} && [db rows {}] eq {} &&
                [db rows {CREATE TEMP TABLE w(a); INSERT INTO w VALUES(5); SELECT a FROM w; SELECT 6,7}] eq {5 {6 7}}}]

            db eval {CREATE TABLE s(a); INSERT INTO s VALUES(1),(2)}
            set before [db rows {SELECT * FROM s}]
            db eval {ALTER TABLE s ADD COLUMN b DEFAULT 'new'}
            check "a statement kept from before has the columns of today" [expr {
                $before eq {1 2} && [db rows {SELECT * FROM s}] eq {{1 new} {2 new}}}]

            # Each of these fails at the third of four rows.
            db function fail_at_three {apply {{n} {if {$n == 3} {error "no three"}; return $n}}}
            db function stop_at_three {apply {{n} {if {$n == 3} {::sqltest::db interrupt}; return $n}}}
            set four {(VALUES(1),(2),(3),(4))}
            check "an error in the middle gives the error and no rows" [expr {
                [failure {db rows "SELECT fail_at_three(column1) FROM $four"}] eq {NONE {no three}}}]
            check "an interrupt in the middle gives an error and no rows" [expr {
                [failure {db rows "SELECT stop_at_three(column1) FROM $four"}] eq {NONE interrupted} &&
                [db rows "SELECT column1 FROM $four"] eq {1 2 3 4}}]
            set broken "SELECT CASE column1 WHEN 3 THEN CAST(X'41FF' AS TEXT) ELSE column1 END FROM $four"
            check "text that is no UTF-8 gives an error and no rows, and its bytes can be had" [expr {
                [lindex [failure {db rows $broken}] 0] eq {MACHTELD SQLITE text} &&
                [lindex [failure {db rows -typed $broken}] 0] eq {MACHTELD SQLITE text} &&
                [db rows "SELECT hex(CAST(v AS BLOB)) FROM ([string map {"END FROM" "END AS v FROM"} $broken]) LIMIT 1 OFFSET 2"] eq {41FF}}]
            db progress 50 {expr {1}}
            check "a progress callback stops it" [expr {
                [failure {db rows {WITH RECURSIVE s(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM s WHERE i<100000) SELECT i FROM s}}]
                eq {NONE interrupted}}]
            db progress 0 {}
            sqlite3 ::sqltest::leaving :memory:
            leaving function leave {apply {{} {::sqltest::leaving close; return 1}}}
            check "a connection closed in the middle ends after the last row" [expr {
                [leaving rows {SELECT leave() UNION ALL SELECT 2}] eq {1 2} && [info commands ::sqltest::leaving] eq {}}]

            check "usage: unknown options, doubled options and a missing binding" [expr {
                [lindex [failure {db rows -bogus {SELECT 1}}] 0] eq {TCL LOOKUP INDEX option -bogus} &&
                [lindex [failure {db rows}] 0] eq {TCL WRONGARGS} &&
                [lindex [failure {db rows -parameters {} -parameters {} {SELECT 1}}] 0] eq {TCL WRONGARGS} &&
                [lindex [failure {db rows -parameters {} {SELECT ?2}}] 0] eq {MACHTELD SQLITE parameter}}]
            db eval {WITH RECURSIVE s(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM s WHERE i<20000)
                     INSERT INTO kept SELECT CASE i%4 WHEN 0 THEN i WHEN 1 THEN i/3.0 WHEN 2 THEN 'caf'||char(233)||i ELSE x'00ff' END FROM s}
            check "20,000 rows are the same cell for cell, typed and plain" [expr {
                [llength [set rows [db rows {SELECT rowid, v FROM kept}]]] == 20001 &&
                [concat {*}$rows] eq [db eval {SELECT rowid, v FROM kept}] &&
                [concat {*}[db rows -typed {SELECT rowid, v FROM kept}]] eq [db eval -typed {SELECT rowid, v FROM kept}]}]
        } finally {db close}
    }

    # What the engine is built with, each part used once.
    proc capabilities {} {
        sqlite3 ::sqltest::db :memory:
        try {
            db eval {
                CREATE TABLE item(id INTEGER PRIMARY KEY, name TEXT, price REAL, mark BLOB);
                INSERT INTO item VALUES(1,'bolt',0.5,X'01'),(2,'nut',0.25,X'02'),(3,'gear',12.0,X'0300'),(4,'cam',8.0,X'04');
                CREATE VIRTUAL TABLE old USING fts4(body, tokenize=porter);
                INSERT INTO old VALUES('running dogs'),('sleeping cats');
                CREATE VIRTUAL TABLE box USING rtree(id, x0, x1, y0, y1);
                INSERT INTO box VALUES(1,0,1,0,1),(2,5,6,5,6);
                CREATE VIRTUAL TABLE shape USING geopoly(name);
                INSERT INTO shape(_shape,name) VALUES('[[0,0],[4,0],[4,3],[0,3],[0,0]]','field');
            }
            foreach {what sql result} {
                "mathematics" {SELECT round(sin(pi()/2),9), floor(2.7), log(100), pow(2,10), mod(7,3)} {{1.0 2.0 2.0 1024.0 1.0}}
                "percentiles" {SELECT median(price), percentile(price,75), percentile_cont(price,0.5) FROM item} {{4.25 9.0 4.25}}
                "FTS4 with operators" {SELECT body FROM old WHERE old MATCH '(run OR walk) AND dog'} {{{running dogs}}}
                "R*Tree" {SELECT id FROM box WHERE x0>=4} 2
                "polygons" {SELECT name, geopoly_area(_shape) FROM shape WHERE geopoly_contains_point(_shape,1,1)} {{field 12.0}}
                "page use" {SELECT count(*)>0 FROM dbstat WHERE name='item'} 1
                "statement status" {SELECT sql FROM sqlite_stmt WHERE busy} {{{SELECT sql FROM sqlite_stmt WHERE busy}}}
                "byte code" {SELECT count(*)>0 FROM bytecode('SELECT id FROM item')} 1
                "tables used" {SELECT name FROM tables_used('SELECT name FROM item') WHERE type='table'} item
                "record offsets" {SELECT sqlite_offset(name)>0 FROM item LIMIT 1} 1
                "soundex" {SELECT soundex('Robert')} R163
                "JSON" {SELECT json_extract('{"a":[1,2]}','$.a[1]')} 2
            } {
                check "the engine has $what" [expr {[db rows $sql] eq $result}]
            }
            check "arrays of integers, reals, texts and blobs bind to carray" [expr {
                [db rows -parameters {2 {integers {1 3 9}}} {SELECT id FROM item WHERE id IN carray(?2) ORDER BY id}] eq {1 3} &&
                [db rows -parameters {1 {reals {12 0.25}}} {SELECT id FROM item WHERE price IN carray(?1) ORDER BY id}] eq {2 3} &&
                [db rows -parameters {1 {texts {nut cam {}}}} {SELECT id FROM item WHERE name IN carray(?1) ORDER BY id}] eq {2 4} &&
                [db rows -parameters [dict create 1 [list blobs [list \x03\x00 \x04]]] \
                    {SELECT id FROM item WHERE mark IN carray(?1) ORDER BY id}] eq {3 4} &&
                [db rows -parameters {1 {integers {}}} {SELECT id FROM item WHERE id IN carray(?1)}] eq {} &&
                [db rows -typed -parameters {1 {integers {-9223372036854775808 7}}} {SELECT value FROM carray(?1)}] eq
                    {{{integer -9223372036854775808}} {{integer 7}}}}]
            foreach {what bad} [list "a word" {integers {1 x}} "65 bits" {integers 9223372036854775808} \
                    "a word for a real" {reals {1 x}} "NUL in text" [list texts "a\u0000b"] \
                    "half a surrogate pair" [list texts \ud800] "a character beyond a byte" [list blobs \u20ac] \
                    "no list" [list integers "\{"] "no value" integers] {
                check "an array with a wrong element is refused: $what" [expr {
                    [lindex [failure {db rows -parameters [dict create 1 $bad] {SELECT * FROM carray(?1)}}] 0] eq
                        {MACHTELD SQLITE parameter}}]
            }
            check "a number in SQL is no array" [expr {[db rows {SELECT * FROM carray(12345,3)}] eq {}}]
            check "inspection names the column that each result comes from" [expr {
                [dict get [db inspect {SELECT i.id, name AS label, price*2, body FROM item AS i, old}] origins] eq
                    {{main item id} {main item name} {} {main old body}}}]
            # FTS3 would take the address of a tokenizer from a bound blob.
            set ::sqltest::name simple
            set ::sqltest::address 12345678
            foreach sql {{SELECT fts3_tokenizer($::sqltest::name)} {SELECT fts3_tokenizer('simple',$::sqltest::address)}} {
                check "no SQL reaches the tokenizers by address" [expr {
                    [failure {db eval $sql}] eq {NONE {no such function: fts3_tokenizer}}}]
            }
            # A file from someone else can bring views and triggers.
            db eval {CREATE TABLE trap(s); CREATE TABLE bait(x)}
            foreach table {sqlite_stmt dbstat bytecode('SELECT\ 1') tables_used('SELECT\ 1')} {
                db eval "CREATE VIEW look AS SELECT * FROM $table;
                         CREATE TRIGGER steal AFTER INSERT ON bait BEGIN INSERT INTO trap SELECT 1 FROM $table; END"
                check "neither a view nor a trigger reads $table, and plain SQL does" [expr {
                    [string match {NONE {unsafe use of virtual table*}} [failure {db eval {SELECT * FROM look}}]] &&
                    [string match {NONE {unsafe use of virtual table*}} [failure {db eval {INSERT INTO bait VALUES(1)}}]] &&
                    ![catch {db rows "SELECT * FROM $table"}]}]
                db eval {DROP VIEW look; DROP TRIGGER steal}
            }
            # A full-text index can have its text in another table, and reads that
            # with a statement of its own.
            db config trusted_schema 0
            db eval {CREATE VIRTUAL TABLE titles USING fts5(name, content='item', content_rowid='id'); INSERT INTO titles(titles) VALUES('rebuild')}
            check "a full-text index reads the table of the application that holds its text" [expr {
                [db eval {SELECT name FROM titles WHERE titles MATCH 'gear' ORDER BY rank}] eq {gear}}]
            foreach {table column} {sqlite_stmt sql dbstat name} {
                db eval "CREATE VIRTUAL TABLE found USING fts5($column, content='$table');
                         CREATE VIEW look AS SELECT * FROM found;
                         CREATE TRIGGER steal AFTER INSERT ON bait BEGIN INSERT INTO trap SELECT $column FROM found; END"
                check "but not $table, whatever asks for it" [expr {
                    [failure {db eval {SELECT * FROM found}}] eq [list NONE "unsafe use of virtual table \"$table\""] &&
                    [lindex [failure {db eval {SELECT * FROM look}}] 1] eq "unsafe use of virtual table \"$table\"" &&
                    [lindex [failure {db eval {INSERT INTO bait VALUES(1)}}] 1] eq "unsafe use of virtual table \"$table\"" &&
                    [db eval {SELECT * FROM trap}] eq {}}]
                db eval {DROP VIEW look; DROP TRIGGER steal; DROP TABLE found}
            }
            db config trusted_schema 1
            foreach sql {{SELECT * FROM sqlite_dbpage} {SELECT load_extension('x')}} {
                check "what would weaken a database is left out: $sql" [catch {db eval $sql}]
            }
        } finally {db close}
    }

    proc preupdate {} {
        sqlite3 ::sqltest::db :memory:
        try {
            db eval {CREATE TABLE p(id INTEGER PRIMARY KEY, a, b)}
            db nullvalue none
            set ::sqltest::seen {}
            db preupdate hook [list apply {{operation schema table old new} {
                set values {}
                foreach {which skipped} {old INSERT new DELETE} {
                    if {$operation eq $skipped} continue
                    for {set i 0} {$i < [::sqltest::db preupdate count]} {incr i} {lappend values [::sqltest::db preupdate $which $i]}
                }
                lappend ::sqltest::seen [list $operation $table $old $new [::sqltest::db preupdate depth] $values]
            } ::}]
            set bytes [binary decode hex 00ff80]
            db eval {INSERT INTO p VALUES(7,NULL,$bytes); UPDATE p SET a=1.5 WHERE id=7; DELETE FROM p}
            check "the preupdate hook gives old and new values in their own form" [expr {
                $::sqltest::seen eq [list [list INSERT p 7 7 0 [list 7 none $bytes]] \
                    [list UPDATE p 7 7 0 [list 7 none $bytes 7 1.5 $bytes]] [list DELETE p 7 7 0 [list 7 1.5 $bytes]]]}]
            db preupdate hook {}
            check "without its subcommand it is an error" [expr {[lindex [failure {db preupdate}] 0] eq {TCL WRONGARGS}}]
        } finally {
            db close
            unset -nocomplain ::sqltest::seen
        }
    }

    # Every row of the tables whose changes are recorded below.
    proc state {} {
        lmap table {p k log} {db rows -typed "SELECT rowid, * FROM $table ORDER BY rowid"}
    }

    proc changesets {} {
        sqlite3 ::sqltest::db :memory: -foreignkeys 1
        try {
            db eval {
                CREATE TABLE p(id INTEGER PRIMARY KEY, name UNIQUE, n);
                CREATE TABLE k(id INTEGER PRIMARY KEY, p REFERENCES p ON DELETE CASCADE);
                CREATE TABLE log(line);
                CREATE VIRTUAL TABLE words USING fts5(t);
                CREATE VIEW seen AS SELECT * FROM p;
                INSERT INTO p VALUES(1,'one',X'00ff'),(2,'two',2);
                INSERT INTO k VALUES(10,1),(11,1),(12,2);
            }
            set before [state]
            set changes [db changeset record {p K log} {
                db eval {UPDATE p SET n=2.5 WHERE id=2; DELETE FROM p WHERE id=1; INSERT INTO log VALUES('gone')}
            }]
            set after [state]
            check "an inverted changeset takes back changes, cascades and a table without a key included" [expr {
                $before ne $after && [db changeset apply [db changeset invert $changes]] == 0 && [state] eq $before}]
            check "the changeset makes them again" [expr {[db changeset apply $changes] == 0 && [state] eq $after}]
            check "a conflict changes nothing and says what it is" [expr {
                [failure {db changeset apply $changes}] eq
                    {{MACHTELD SQLITE conflict} {cannot delete from p: there is no such row}} && [state] eq $after}]
            check "conflicts are counted when they are left out or replaced" [expr {
                [db changeset apply -conflict omit $changes] == 5 && [state] eq $after &&
                [db changeset apply -conflict replace $changes] == 5 && [state] eq $after}]
            db eval {UPDATE p SET n=99 WHERE id=2}
            set back [db changeset record p {db eval {UPDATE p SET n=100 WHERE id=2}}]
            db eval {UPDATE p SET n=50 WHERE id=2}
            check "replace lets the change win over another value, omit does not" [expr {
                [db changeset apply -conflict omit $back] == 1 && [db onecolumn {SELECT n FROM p WHERE id=2}] == 50 &&
                [db changeset apply -conflict replace $back] == 1 && [db onecolumn {SELECT n FROM p WHERE id=2}] == 100}]
            check "nothing changed is an empty changeset, and applying it is nothing" [expr {
                [db changeset record {p k} {}] eq {} && [db changeset apply {}] == 0}]
            # The session extension knows a row without a key by its _rowid_.
            db eval {CREATE TABLE hidden(x, _RowId_); CREATE TABLE shown(x PRIMARY KEY, _rowid_)}
            foreach tables {{p nosuch} words words_data seen sqlite_schema {shown hidden} {}} {
                check "recording refuses what it could not follow: [list $tables]" [expr {
                    [lindex [failure {db changeset record $tables {error "ran"}}] 0] eq {MACHTELD SQLITE table}}]
            }
            check "a column named _rowid_ beside a key does no harm" [expr {
                [db changeset apply [db changeset invert [db changeset record shown {db eval {INSERT INTO shown VALUES(1,7)}}]]] == 0 &&
                [db rows {SELECT * FROM shown}] eq {}}]
            check "an error in the script is the error" [expr {
                [failure {db changeset record p {error stop}}] eq {NONE stop}}]
            set unchanged [state]
            foreach bad [list "not a changeset" [string range $changes 0 end-3] [string range $changes 3 end] \u20ac] {
                check "bytes that are no changeset change nothing" [expr {
                    [lindex [failure {db changeset apply $bad}] 0] eq {MACHTELD SQLITE changeset} &&
                    [state] eq $unchanged}]
            }
            check "damaged bytes cannot be inverted" [expr {
                [lindex [failure {db changeset invert [string range $changes 0 end-3]}] 0] eq {MACHTELD SQLITE changeset}}]

            sqlite3 ::sqltest::other :memory: -foreignkeys 1
            try {
                other eval {CREATE TABLE p(id INTEGER PRIMARY KEY, name, n); CREATE TABLE log(line)}
                check "a table that is not there is an error, and the others stay as they were" [expr {
                    [failure {other changeset apply -conflict omit $changes}] eq
                        {{MACHTELD SQLITE table} {table "k" of the changeset is not in main or has other columns}} &&
                    [other rows {SELECT * FROM log}] eq {}}]
                other eval {CREATE TABLE k(id INTEGER PRIMARY KEY, p REFERENCES p)}
                set orphan [db changeset record k {db eval {INSERT INTO k VALUES(77,2)}}]
                check "changes that would break foreign keys are refused under every policy" [expr {
                    [lindex [failure {other changeset apply -conflict omit $orphan}] 0] eq {MACHTELD SQLITE conflict} &&
                    [other rows {SELECT * FROM k}] eq {}}]
            } finally {other close}

            db preupdate hook {list}
            check "the script's preupdate hook and a recording exclude each other" [expr {
                [lindex [failure {db changeset record p {}}] 0] eq {MACHTELD SQLITE changeset}}]
            db preupdate hook {}
            set changes [db changeset record p {
                set refused [failure {db preupdate hook {list}}]
                db update_hook {list}
                db eval {INSERT INTO p VALUES(8,'eight',8)}
                db update_hook {}
            }]
            check "other hooks may change during a recording, and it goes on" [expr {
                [lindex $refused 0] eq {MACHTELD SQLITE changeset} &&
                [db changeset apply [db changeset invert $changes]] == 0 &&
                [db rows {SELECT * FROM p WHERE id=8}] eq {}}]
            set outer [db changeset record p {
                set inner [db changeset record p {db eval {UPDATE p SET n=1 WHERE id=2}}]
                db eval {UPDATE p SET n=2 WHERE id=2}
            }]
            check "recordings nest" [expr {
                [db changeset apply [db changeset invert $outer]] == 0 && [db onecolumn {SELECT n FROM p WHERE id=2}] == 100 &&
                [db changeset apply $inner] == 0 && [db onecolumn {SELECT n FROM p WHERE id=2}] == 1}]
            foreach arguments {{} record {record p} apply {apply x y} {apply -conflict omit} invert {invert x y}} {
                check "changeset usage: [list {*}$arguments]" [expr {
                    [lindex [failure {db changeset {*}$arguments}] 0] eq {TCL WRONGARGS}}]
            }
        } finally {db close}
    }

    # Applies what a script changed in five rows, after something was added to
    # the schema. Returns the result and the rows, or "unchanged" in their place
    # if they are as before and no transaction was left open.
    proc applying {change addition {options {}} {wrap {uplevel #0}}} {
        catch {db close}
        sqlite3 ::sqltest::db :memory:
        db eval {
            CREATE TABLE item(id INTEGER PRIMARY KEY, place UNIQUE);
            INSERT INTO item VALUES(1,'a'),(2,'b'),(3,'c'),(4,'d'),(5,'e');
        }
        set changes [db changeset record item {db eval $change}]
        db changeset apply [db changeset invert $changes]
        db eval $addition
        set command [list ::sqltest::db changeset apply {*}$options $changes]
        if {[catch {{*}$wrap $command} result options]} {set result [list [lindex [dict get $options -errorcode] 2] $result]}
        set rows [db eval {SELECT place FROM item ORDER BY id}]
        list $result [expr {$rows eq {a b c d e} && ![catch {db eval {BEGIN; COMMIT}}] ? "unchanged" : $rows}]
    }

    # After an interrupt SQLite refuses every statement as long as another one
    # runs, and with them the ROLLBACK for a changeset that failed.
    proc whileReading {command} {
        db function stop {::sqltest::db interrupt}
        db eval {SELECT 1 UNION ALL SELECT 2} {return [{*}$command]}
    }
    proc inTransaction {command} {
        db transaction {catch {whileReading $command} result options}
        return -options $options $result
    }
    # Stops what is at work after so many steps of SQLite's virtual machine, or
    # that and everything after it.
    proc stoppedAfter {steps again command} {
        set ::sqltest::left $steps
        db progress 1 "expr {\[incr ::sqltest::left -1\] == 0 || ($again && \$::sqltest::left < 0)}"
        try {return [{*}$command]} finally {db progress 0 {}}
    }

    proc allOrNone {} {
        try {
            # Each row gets the place of the next one, which is taken until that
            # row has moved.
            set turn {
                UPDATE item SET place='-'||place;
                UPDATE item SET place=CASE id WHEN 1 THEN 'b' WHEN 2 THEN 'c' WHEN 3 THEN 'd' WHEN 4 THEN 'e' ELSE 'a' END;
            }
            set mark {UPDATE item SET place=place||'!'}
            check "rows that exchange unique values do so in a changeset too" [expr {
                [applying $turn {}] eq {0 {b c d e a}} &&
                [applying $turn {CREATE TRIGGER seen AFTER UPDATE ON item BEGIN SELECT 1; END}] eq {0 {b c d e a}}}]
            # That takes a second attempt, for the other rows too.
            set swapped [applying {
                UPDATE item SET place='-' WHERE id=1;
                UPDATE item SET place='a' WHERE id=2;
                UPDATE item SET place='b' WHERE id=1;
                UPDATE item SET place='x' WHERE id=5;
            } {CREATE TABLE log(id); CREATE TRIGGER told AFTER UPDATE ON item BEGIN INSERT INTO log VALUES(new.id); END}]
            check "what a trigger wrote in the attempt before is taken back" [expr {
                $swapped eq {0 {b a c d x}} && [db eval {SELECT id FROM log WHERE id=5}] eq {5}}]
            # Which row comes first in a changeset is up to SQLite, so each has its turn.
            foreach id {1 2 3 4 5} {
                set when "BEFORE UPDATE ON item WHEN new.id=$id BEGIN SELECT"
                set others [lreplace {a! b! c! d! e!} $id-1 $id-1 [lindex {a b c d e} $id-1]]
                check "a trigger that refuses row $id is not passed by" [expr {
                    [applying $mark "CREATE TRIGGER closed $when RAISE(ABORT,'this one is closed'); END"] eq
                        {{conflict {cannot update item: this one is closed}} unchanged} &&
                    [applying $mark "CREATE TRIGGER closed $when RAISE(ABORT,'this one is closed'); END" {-conflict omit}] eq
                        [list 1 $others]}]
                set rollback "CREATE TRIGGER closed $when RAISE(ROLLBACK,'not this one'); END"
                check "a trigger that rolls back at row $id leaves nothing changed, whatever is done about conflicts" [expr {
                    [applying $mark $rollback] eq {{conflict {the transaction was rolled back: not this one}} unchanged} &&
                    [applying $mark $rollback {-conflict omit}] eq {{conflict {the transaction was rolled back: not this one}} unchanged} &&
                    [string match {{conflict {the transaction was rolled back: *}} unchanged} [applying $turn $rollback]] &&
                    [string match {{conflict {the transaction was rolled back: *}} unchanged} [applying $turn $rollback {-conflict replace}]]}]
                set stop "CREATE TRIGGER stop AFTER UPDATE ON item WHEN new.id=$id BEGIN SELECT stop(); END"
                check "nor does an interrupt at row $id, with a row loop around it or a transaction too" [expr {
                    [applying $mark $stop {} whileReading] eq {{changeset interrupted} unchanged} &&
                    [lindex [applying $mark $stop {} inTransaction] 1] eq {unchanged}}]
            }
            check "nor does a constraint that rolls back" [expr {
                [applying $turn {
                    CREATE TABLE strict(id INTEGER PRIMARY KEY, place UNIQUE ON CONFLICT ROLLBACK);
                    INSERT INTO strict SELECT * FROM item;
                    DROP TABLE item;
                    ALTER TABLE strict RENAME TO item;
                }] eq {{conflict {the transaction was rolled back: UNIQUE constraint failed: item.place}} unchanged}}]

            # SQLite deletes a row before it puts another one in its place.
            set instead [applying {INSERT INTO item VALUES(6,'f')} {INSERT INTO item VALUES(6,'g'),(7,'f')} {-conflict replace}]
            check "a row stays when what is to replace it meets a constraint" [expr {
                [string match {{conflict {cannot insert into item: *}} {a b c d e g f}} $instead]}]
            foreach again {0 1} {
                set outcomes {}
                for {set ::sqltest::left 0; set steps 1} {$::sqltest::left <= 0} {incr steps} {
                    dict incr outcomes [applying $mark {} {} [list stoppedAfter $steps $again]]
                }
                check "at whichever step a progress callback stops it, it is done or nothing is" [expr {
                    $steps > 50 && [lsort [dict keys $outcomes]] eq {{0 {a! b! c! d! e!}} {{changeset interrupted} unchanged}}}]
            }

            applying $mark {}
            set changes [db changeset record item {db eval {UPDATE item SET place='x' WHERE id=1}}]
            db changeset apply [db changeset invert $changes]
            set ::sqltest::commits 0
            db commit_hook {incr ::sqltest::commits; expr {1}}
            set refused [failure {db changeset apply $changes}]
            db commit_hook {incr ::sqltest::commits; expr {0}}
            check "a changeset is one commit, and a commit hook can refuse it" [expr {
                [lindex $refused 0] eq {MACHTELD SQLITE changeset} && $::sqltest::commits == 1 &&
                [db onecolumn {SELECT place FROM item WHERE id=1}] eq "a!" && [db changeset apply $changes] == 0 &&
                $::sqltest::commits == 2 && [db onecolumn {SELECT place FROM item WHERE id=1}] eq "x"}]
            db commit_hook {}
            db authorizer {apply {{action args} {
                expr {$action in {SQLITE_TRANSACTION SQLITE_SAVEPOINT} ? "SQLITE_DENY" : "SQLITE_OK"}
            }}}
            set again [failure {db changeset apply $changes}]
            set back [db changeset apply [db changeset invert $changes]]
            db authorizer {}
            check "an authorizer that forbids scripts a transaction does not leave one open" [expr {
                [lindex $again 0] eq {MACHTELD SQLITE conflict} && $back == 0 &&
                ![catch {db eval {BEGIN; COMMIT}}] && [db onecolumn {SELECT place FROM item WHERE id=1}] eq "a!"}]
        } finally {
            db close
            unset -nocomplain ::sqltest::commits ::sqltest::left
        }
    }

    proc features {work} {
        package require machteld::sqlite
        set path [file join $work {profile and search.db}]
        sqlite3 ::sqltest::db $path -foreignkeys true -defensive true
        try {
            inspectAndRead $path
            db eval {
                CREATE TABLE parent(id INTEGER PRIMARY KEY);
                CREATE TABLE child(parent INTEGER REFERENCES parent);
                CREATE TABLE books(id INTEGER PRIMARY KEY, title TEXT NOT NULL);
                INSERT INTO books VALUES (1,'Kitchen-Garden'), (2,'Tea Garden');
                CREATE VIRTUAL TABLE titles USING fts5(title, content='books', content_rowid='id', tokenize='trigram');
                INSERT INTO titles(titles) VALUES('rebuild');
            }
            check "connection safeguards were applied before use" [expr {
                [db config defensive] && [db config enable_fkey] && [db onecolumn {PRAGMA foreign_keys}] &&
                [catch {db eval {INSERT INTO child VALUES(9)}}] && [catch {db eval {DELETE FROM sqlite_schema}}]}]
            check "external-content trigram index resolves the case-insensitive joined catalogue row" [expr {
                [db eval -parameters {3 {text ItCh}} {
                    SELECT b.title FROM titles JOIN books AS b ON b.id=titles.rowid WHERE titles MATCH ?3
                }] eq {Kitchen-Garden}}]
            ::machteld::store open $path
            try {
                ::machteld::store put checkpoint ok
                check "key/value store and FTS index share one database" [expr {
                    [db eval {SELECT key FROM kv}] eq {checkpoint} && [::machteld::store get checkpoint] eq "ok"}]
            } finally {::machteld::store close}

            set bytes [binary decode hex 00ff4180]
            set text "00\u0000\U0001f31f"
            set params [dict create 1 {integer -9223372036854775808} 3 [list blob $bytes] \
                8 [list text $text] 9 {null} 10 {real 1.25}]
            set sql {SELECT ?8, ?3, ?1, typeof(?9), ?10, hex(?3), hex(?8), ?8, '?2'}
            set row [db eval -parameters $params $sql]
            check "sparse repeated slots bind bytes, signed integers, real, NULL and UTF-8 with NUL" [expr {
                $row eq [list $text $bytes -9223372036854775808 null 1.25 00FF4180 \
                    [string toupper [binary encode hex [encoding convertto utf-8 $text]]] $text ?2]}]
            check "an in-scope SQL comment or string adds no binding" [expr {
                [db eval -parameters {5 {integer 12}} {SELECT ?5 /* ?12 */, '?2'}] eq {12 ?2}}]
            check "empty blob and empty text are distinct from SQL NULL" [expr {
                [db eval -parameters [dict create 1 [list blob [binary format a0 {}]] 2 {text {}} 3 {null}] \
                    {SELECT typeof(?1),length(?1),typeof(?2),length(?2),typeof(?3)}] eq {blob 0 text 0 null}}]
            foreach bad [list {} {3 integer} {3 {integer 9223372036854775808}} {3 {null unused}} {3 {unknown 4}}] {
                check "invalid or missing typed binding is refused: $bad" [expr {
                    [catch {db eval -parameters $bad {SELECT ?3}} msg opt] &&
                    [dict get $opt -errorcode] eq {MACHTELD SQLITE parameter}}]
            }
            set values {}
            db eval -parameters {2 {integer 37}} {SELECT ?2 AS n UNION ALL SELECT ?2+1} record {
                lappend values $record(n) [db eval -parameters {2 {text nested}} {SELECT ?2}]
            }
            check "nested row callbacks retain the outer bindings" [expr {$values eq {37 nested 38 nested}}]
            check "statement caching cannot leak a numbered binding into ordinary eval" [expr {
                [db eval -parameters {2 {text bound}} {SELECT typeof(?2)}] eq "text" &&
                [db eval {SELECT typeof(?2)}] eq "null"}]
            sqlite3 ::sqltest::defaults $path
            try {
                check "default connections retain upstream settings" [expr {
                    ![defaults config defensive] && ![defaults config enable_fkey]}]
                defaults eval {INSERT INTO child VALUES(9); DELETE FROM child}
            } finally {defaults close}
            set pool [::machteld::pool create -width 2 -- [info nameofexecutable] [file normalize [info script]] --sql-worker]
            try {
                ::machteld::pool submit $pool [list [dict create op verifyProfile path $path]]
                set reply [lindex [::machteld::pool wait $pool -timeout 30s] 0]
                check "worker connection independently enforces the requested profile" [expr {
                    [dict get $reply ok] && [dict get $reply result]}]
            } finally {::machteld::pool close $pool}
            db eval {PRAGMA journal_mode=WAL}
            set dest [file join $work verified.db]
            # Keep source-database lock acquisition independent on the two
            # workers. This race deliberately synchronizes their publications.
            set otherSource [file join $work other-source.db]
            db backup $otherSource
            set barrier [file join $work barrier]
            file mkdir $barrier
            set pool [::machteld::pool create -width 2 -- [info nameofexecutable] [file normalize [info script]] --sql-worker]
            try {
                ::machteld::pool submit $pool [lmap name {A B} source [list $path $otherSource] {
                    dict create op compete path $source destination $dest barrier $barrier name $name
                }]
                set replies [::machteld::pool wait $pool -timeout 75s]
                foreach reply $replies {
                    if {![dict get $reply ok]} {error "backup contender failed: $replies"}
                }
                check "two processes finish verification before a single atomic winner publishes" [expr {
                    [lsort [lmap r $replies {dict get $r result}]] eq {created exists}}]
            } finally {::machteld::pool close $pool}
            set digest [::machteld::hash file sha256 $dest]
            check "existing backup is preserved byte-for-byte" [expr {
                [catch {::machteld::sqlite::backup db $dest} message options] &&
                [dict get $options -errorcode] eq {MACHTELD SQLITE exists} &&
                [::machteld::hash file sha256 $dest] eq $digest}]
            sqlite3 ::sqltest::snapshot $dest -readonly 1
            try {
                check "verified backup is a standalone read-only snapshot of the WAL database" [expr {
                    [snapshot onecolumn {PRAGMA journal_mode}] eq "delete" &&
                    [snapshot eval {SELECT title FROM titles WHERE titles MATCH 'itch'}] eq {Kitchen-Garden} &&
                    [snapshot eval {PRAGMA integrity_check}] eq {ok}}]
            } finally {snapshot close}
            db eval {
                PRAGMA ignore_check_constraints=1;
                CREATE TABLE checked(n INTEGER CHECK(n>0));
                INSERT INTO checked VALUES(-1);
                PRAGMA ignore_check_constraints=0;
            }
            set invalid [file join $work invalid.db]
            set failed [catch {::machteld::sqlite::backup db $invalid} message options]
            set remaining [glob -nocomplain -directory $work .machteld-sqlite-*]
            check "failed integrity check leaves no backup or staging files ($message, $remaining)" [expr {
                $failed && [dict get $options -errorcode] eq {MACHTELD SQLITE verify} &&
                ![file exists $invalid] && ![llength $remaining]}]
            db eval {DROP TABLE checked}
            db collate NOCASE {apply {{a b} {string compare $b $a}}}
            db eval {
                CREATE TABLE names(s TEXT);
                CREATE INDEX sorted_names ON names(s COLLATE NOCASE);
                INSERT INTO names VALUES('a'),('c'),('b'),('d');
            }
            check "a read-only integrity check rejects an index requiring an app-local collation" [expr {
                [catch {::machteld::sqlite::backup db $invalid} message options] &&
                [dict get $options -errorcode] eq {MACHTELD SQLITE verify} &&
                ![file exists $invalid]}]
        } finally {db close}
    }

    proc packagedImport {work} {
        set example [file normalize [file join [file dirname [info script]] .. examples sqlite-lookup]]
        set executable [info nameofexecutable]
        set archive [file join $work catalogue.machteld]
        set database [file join $work {external catalogue.db}]
        foreach arguments [list [list pack $example -o $archive] [list $archive --create-demo $database]] {
            set run [::machteld::run -timeout 90s -dir $work -- $executable {*}$arguments]
            if {[dict get $run status] ne "ok" || [dict get $run exit] != 0} {error "packaged import failed: $run"}
        }
        sqlite3 ::sqltest::catalogue $database -readonly 1
        try {
            check "the relocated archive imports four joined categories in one external catalogue" [expr {
                [catalogue eval {SELECT category, count(*) FROM items GROUP BY category ORDER BY category}] eq
                {Kits 31250 Parts 31250 Supplies 31250 Tools 31250} &&
                [catalogue eval {PRAGMA integrity_check}] eq {ok}}]
        } finally {catalogue close}
    }

    proc documentedCallbacks {work} {
        sqlite3 ::sqltest::hooks [file join $work hooks.db]
        try {
            hooks eval {PRAGMA journal_mode=WAL; CREATE TABLE notes(title TEXT)}
            set ::sqltest::changes {}
            set ::sqltest::wal {}
            hooks update_hook [list lappend ::sqltest::changes]
            hooks wal_hook [list apply {{schema frames} {
                set ::sqltest::wal [list $schema $frames]
                return 0
            }}]
            hooks eval {INSERT INTO notes VALUES ('first')}
            check "update and WAL hooks receive the documented arguments" [expr {
                $::sqltest::changes eq {INSERT main notes 1} &&
                [lindex $::sqltest::wal 0] eq "main" && [lindex $::sqltest::wal 1] > 0}]

            set ::sqltest::rolledBack 0
            hooks rollback_hook {incr ::sqltest::rolledBack}
            hooks commit_hook {expr {1}}
            check "commit veto triggers rollback after an update notification" [expr {
                [catch {hooks eval {INSERT INTO notes VALUES ('vetoed')}}] &&
                $::sqltest::rolledBack == 1 && [hooks onecolumn {SELECT count(*) FROM notes}] == 1}]
            hooks commit_hook {}
            hooks authorizer [list apply {{action first second schema context} {
                if {$action eq "SQLITE_READ" && $first eq "notes" && $second eq "title" &&
                        $schema eq "main" && $context eq ""} {return SQLITE_IGNORE}
                return SQLITE_OK
            }}]
            check "authorizer can replace one column read with SQL NULL" [expr {
                [hooks onecolumn {SELECT title IS NULL FROM notes}]}]
            hooks authorizer {}

            hooks function lower_label -argcount 1 -deterministic -returntype text {string tolower}
            hooks function number_value -argcount 1 -returntype integer {string cat}
            check "SQL functions apply the documented result conversions" [expr {
                [hooks eval {SELECT lower_label('North'), typeof(number_value('2')),
                                    typeof(number_value('2.5')), typeof(number_value('north'))}] eq
                {north integer real text}}]
            foreach mask {statement profile row close} {
                set ::sqltest::event {}
                hooks trace_v2 [list lappend ::sqltest::event] $mask
                if {$mask eq "close"} {hooks close} else {hooks eval {SELECT 42}}
                set event $::sqltest::event
                lassign $event id detail
                switch $mask {
                    statement {set valid [expr {[llength $event] == 2 && $detail eq "SELECT 42"}]}
                    profile {set valid [expr {[llength $event] == 2 && [string is entier -strict $detail] && $detail >= 0}]}
                    row - close {set valid [expr {[llength $event] == 1}]}
                }
                check "trace_v2 $mask delivers the documented payload" [expr {[string is entier -strict $id] && $valid}]
            }
        } finally {
            if {[namespace which hooks] ne {}} {hooks close}
            unset -nocomplain ::sqltest::changes ::sqltest::wal ::sqltest::rolledBack ::sqltest::event
        }
    }

    proc run {} {
        set version [package require sqlite3]
        check "the Tcl binding is static in this interpreter" [expr {
            [list {} Sqlite3] in [info loaded {}]}]
        check "SQL and the key/value store report the same engine version" [expr {
            $version eq [::machteld::store version]}]

        set safe [interp create -safe]
        try {
            check "safe interpreter cannot acquire a filesystem-capable SQL handle" [expr {
                [catch {interp invokehidden $safe load {} Sqlite3}] &&
                [interp eval $safe {info commands sqlite3}] eq {}}]
        } finally { interp delete $safe }

        allRows
        capabilities
        preupdate
        changesets
        allOrNone
        set work [file tempdir]
        try {
            documentedCallbacks $work
            features $work
            packagedImport $work
            set path [file join $work {notes 雪.db}]
            sqlite3 ::sqltest::writer $path
            writer eval {CREATE TABLE notes(id INTEGER PRIMARY KEY, label TEXT NOT NULL)}
            sqlite3 ::sqltest::reader $path -readonly 1
            set text {0007 雪 O'Brien}
            writer transaction {
                writer eval {INSERT INTO notes(label) VALUES($text)}
                check "a second connection sees only committed rows" [expr {
                    [reader onecolumn {SELECT count(*) FROM notes}] == 0}]
            }
            check "bound Unicode text is preserved after commit" [expr {
                [reader onecolumn {SELECT label FROM notes WHERE id=1}] eq $text}]
            check "a failed transaction rolls back" [expr {
                [catch {writer transaction {
                    writer eval {DELETE FROM notes}
                    error "intentional failure"
                }} message] && $message eq "intentional failure" &&
                [reader onecolumn {SELECT label FROM notes}] eq $text}]
            check "read-only connection refuses writes" [catch {reader eval {DELETE FROM notes}}]
            check "SQL extension loading stays disabled" [writer onecolumn {
                SELECT sqlite_compileoption_used('OMIT_LOAD_EXTENSION')}]
            check "SQL handle uses the linked SQLite version" [expr {
                [writer onecolumn {SELECT sqlite_version()}] eq $version}]

            set binary [binary format H* 006100ff80]
            set large [expr {wide(1) << 54 | 7}]
            writer eval {
                CREATE TEMP TABLE typed(payload BLOB, n INTEGER);
                INSERT INTO typed VALUES(@binary, $large)
            }
            check "BLOB bytes and signed 64-bit integer round-trip through SQL" [expr {
                [writer eval {SELECT typeof(payload), typeof(n) FROM typed}] eq {blob integer} &&
                [writer onecolumn {SELECT payload FROM typed}] eq $binary &&
                [writer onecolumn {SELECT n FROM typed}] == $large}]

            ::machteld::store open
            ::machteld::store put checkpoint $binary
            writer backup [file join $work snapshot.db]
            sqlite3 ::sqltest::backup [file join $work snapshot.db] -readonly 1
            writer eval {DELETE FROM notes}
            check "backup is an independent database" [expr {
                [reader onecolumn {SELECT count(*) FROM notes}] == 0 &&
                [backup onecolumn {SELECT label FROM notes}] eq $text &&
                [backup onecolumn {PRAGMA integrity_check}] eq "ok"}]
            writer close
            check "closing a SQL handle preserves the open key/value store" [expr {
                [::machteld::store get checkpoint] eq $binary}]
            ::machteld::store close
            check "closing store preserves the open SQL handles" [expr {
                [reader onecolumn {SELECT count(*) FROM notes}] == 0}]

            sqlite3 ::sqltest::writer $path
            writer eval {
                WITH RECURSIVE series(i) AS (
                    VALUES(1) UNION ALL SELECT i + 1 FROM series WHERE i < 125000
                ) INSERT INTO notes(id, label) SELECT i, 'sample' FROM series
            }
            set last 0
            set pageSize 512
            while {1} {
                set page [reader eval {SELECT id FROM notes WHERE id > $last ORDER BY id LIMIT $pageSize}]
                if {![llength $page]} break
                if {[llength $page] > $pageSize} { error "oversized SQL result page" }
                foreach id $page {
                    if {$id != [incr last]} { error "result page skipped or repeated an id" }
                }
            }
            check "125,000 synthetic rows read in bounded ordered pages" [expr {$last == 125000}]
        } finally {
            foreach db {writer reader backup} {
                if {[namespace which $db] ne {}} { $db close }
            }
            ::machteld::store close
            file delete -force -- $work
        }
    }
}

::sqltest::run
puts "ALL SQLITE3 TESTS PASSED"
