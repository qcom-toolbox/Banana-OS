// @NAME@ - press F5 to compile and run it
use std::io::{self, Write};

fn main() {
    println!("Hello from Rust!");
    print!("What is your name? ");
    io::stdout().flush().unwrap();
    let mut name = String::new();
    if io::stdin().read_line(&mut name).is_ok() {
        println!("Nice to meet you, {}.", name.trim_end());
    }
}
