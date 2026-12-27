// @NAME@ - press F5 to compile and run it
#include <iostream>
#include <string>

int main() {
    std::string name;
    std::cout << "Hello from C++!\nWhat is your name? " << std::flush;
    if (std::getline(std::cin, name)) std::cout << "Nice to meet you, " << name << ".\n";
}
