// @NAME@ - press F5 to compile and run it
package main

import (
	"bufio"
	"fmt"
	"os"
)

func main() {
	fmt.Println("Hello from Go!")
	fmt.Print("What is your name? ")
	in := bufio.NewScanner(os.Stdin)
	if in.Scan() {
		fmt.Printf("Nice to meet you, %s.\n", in.Text())
	}
}
