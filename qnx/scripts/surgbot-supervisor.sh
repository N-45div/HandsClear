#!/bin/sh
# Run at the controller by the supervisor, after walking to the cell: take
# "unknown" off the list of people inside. The cell screen says to type
# "supervisor". Nothing is changed unless all three questions get the full
# word yes, and even then somebody still has to press start.
CELL=/dev/cell

list()      # sets: count, names
{
    line=
    read line <$CELL 2>/dev/null
    set -- $line
    if [ "$1" != inside ] || [ $# -lt 2 ]; then
        echo "The cell keeper does not answer. Nothing was changed." >&2
        exit 1
    fi
    count=$2
    shift 2
    names=$*
}
show()
{
    list
    if [ "$count" = 0 ]; then
        echo "On the list now: nobody"
    else
        echo "On the list now ($count): $names"
    fi
}
ask()
{
    printf '%s Type yes: ' "$1"
    answer=
    read answer
    if [ "$answer" != yes ]; then
        echo "Not confirmed. Nothing was changed."
        exit 0
    fi
}

show
found=
for n in $names; do
    [ "$n" = unknown ] && found=1
done
if [ -z "$found" ]; then
    echo "\"unknown\" is not on the list. Nothing to clear here."
    echo "People on it sign out with their own code."
    exit 0
fi
echo "\"unknown\" means somebody may be inside, and nobody knows who."
echo "Only take it off if you have looked yourself."
ask "Did you walk to the cell yourself?"
ask "Is nobody inside and nobody behind the arm?"
ask "Do all people agree that it is clear?"

if ! ( echo "override unknown" >$CELL ) 2>/dev/null; then
    echo "The cell keeper refused (are you root?). Nothing was changed." >&2
    exit 1
fi
show
echo "The arm still waits for start. Somebody has to press start."
