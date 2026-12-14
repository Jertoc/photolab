#pragma once

#include <functional>

// Runs rows(first, last) over bands of 32 rows of height on as many threads as are free: the cores,
// divided among the global pool's busy workers when called from one. A thread that can't start
// leaves its bands to the others. The bands may be any run of indices, such as columns.
void inBands(int height, const std::function<void(int, int)> &rows);
