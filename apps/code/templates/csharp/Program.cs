using System;

/// <summary>@NAME@ - press F5 to compile and run it</summary>
class Program
{
    static void Main(string[] args)
    {
        Console.WriteLine("Hello from C#!");
        Console.Write("What is your name? ");
        string name = Console.ReadLine();
        if (name != null) Console.WriteLine($"Nice to meet you, {name}.");
    }
}
