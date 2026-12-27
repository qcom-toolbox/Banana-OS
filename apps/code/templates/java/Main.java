import java.util.Scanner;

/** @NAME@ - press F5 to compile and run it */
public class Main {
    public static void main(String[] args) {
        System.out.println("Hello from Java!");
        System.out.print("What is your name? ");
        Scanner in = new Scanner(System.in);
        if (in.hasNextLine()) System.out.println("Nice to meet you, " + in.nextLine() + ".");
    }
}
