#!/bin/bash
set -e

# grep -P needs a UTF-8 locale; Git Bash sets none by default.
export LC_ALL=C.UTF-8

echo "Codestyle check script:"
echo

declare -A singleLineRegexChecks=(
    ["LOG_.+GetCounter"]="Use ObjectGuid::ToString().c_str() method instead of ObjectGuid::GetCounter() when logging. Check the lines above"
    ["[[:blank:]]$"]="Remove whitespace at the end of the lines above"
    ["\t"]="Replace tabs with 4 spaces in the lines above"
)

for check in ${!singleLineRegexChecks[@]}; do
    echo "  Checking RegEx: '${check}'"

    status=0
    grep -P -r -I -n "${check}" src || status=$?
    # 1 is "no match"; 0 is a finding, anything else means grep could not check.
    if [ "$status" -ne 1 ]; then
        echo
        echo "${singleLineRegexChecks[$check]}"
        exit 1
    fi
done

declare -A multiLineRegexChecks=(
    ["LOG_[^;]+GetCounter"]="Use ObjectGuid::ToString().c_str() method instead of ObjectGuid::GetCounter() when logging. Check the lines above"
    ["\n\n\n"]="Multiple blank lines detected, keep only one. Check the files above"
)

for check in ${!multiLineRegexChecks[@]}; do
    echo "  Checking RegEx: '${check}'"

    status=0
    grep -Pzo -r -I "${check}" src || status=$?
    # 1 is "no match"; 0 is a finding, anything else means grep could not check.
    if [ "$status" -ne 1 ]; then
        echo
        echo
        echo "${multiLineRegexChecks[$check]}"
        exit 1
    fi
done

echo
echo "Everything looks good"
