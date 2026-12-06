#!/bin/sh
set -e
cd "$(dirname "$0")"
g++ -std=c++20 -O1 -Wall -Wextra -I../src/core test_core.cpp -pthread -o test_core
./test_core
