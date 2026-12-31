#pragma once
namespace pectin::header {
void prepare() noexcept;
void start() noexcept;

// A line of the board itself on a pin that apps cannot claim. The handler runs in the interrupt
// when the line is low, with the pin silent until listen_to_board() is called. One pin at most.
bool watch_board(unsigned pin, void (*handler)()) noexcept;
void listen_to_board() noexcept;
// Sets the pin's interrupt up again after a sleep, which may have taken RP1's power.
void watch_board_again() noexcept;
}
