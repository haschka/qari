#!/bin/sh
# the checks are part of the program itself
exec "${PROGRAM:?}" --selftest
