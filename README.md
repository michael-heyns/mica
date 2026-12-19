# Mica

Mica (code name) is a small C#-flavoured language for embedded and small PC programs. The `mica` compiler checks
your classes and writes plain, readable C.

<img width="715" height="580" alt="mica" src="https://github.com/user-attachments/assets/ef3ed0c7-dc1b-4fa8-9f0e-f6b92a729303" />

```csharp
class Counter
{
    int n;
    Counter() { n = 0; }
    void Add(int k) { n += k; }
    int Get() { return n; }
}

int main()
{
    Counter c;
    c.Add(3);
    printf("%d\n", c.Get());<img width="715" height="580" alt="mica" src="https://github.com/user-attachments/assets/434094ba-86f3-4715-b82c-b47bc671e299" />

    return 0;
}
```

* **[GUIDE.md](GUIDE.md)** - the user guide: getting started, the language, configuration, embedded features
  (big objects on the heap, hardware registers, interrupt handlers, critical sections, stack analysis), and a
  list of the error messages you will meet.
* [examples](examples) - the programs from the guide, plus `examples\grammar`, a showcase of every grammar element (not for real use); the test suite builds and runs them.
* [DESIGN.md](DESIGN.md) - how Mica works and why each decision was made. [GRAMMAR.ebnf](GRAMMAR.ebnf) - the grammar.

Build: `MSBuild.exe Mica.sln /p:Configuration=Release /p:Platform=x64` (Visual Studio 2026, C++ tools).
Test: `powershell -File tests\run-tests.ps1`.
