# Readme and docs updates

- Keep [README.md](README.md) light, [docs](docs) can be used for more details.

# C++ coding guidelines

- Use curly braces for every block, including single-statement and empty branches and loops.
- Use simple c++ concepts, don't get too fancy.
    - E.g. Prefer regular named functions. Use lambdas only when absolutely necessary.

# Testing

- Focus tests on important behavior, meaningful edge cases, and regressions. Skip trivial or low-impact tests.
- Don't compromise the implementation to make it easier to write test.
- Add interfaces and fields only when the current requirements need them.

## Python Environment

During development use the Miniconda environment named `alphawire` if available. 
This has meson, ninja and dependencies needed for building the Python binding.

Activate this environment before running any Python-related commands or scripts for `awire`.

To activate the environment:
```
conda activate alphawire
```

## Running the `awire` Wrapper

When working with the `awire` component:

1.  **Navigate to the `pyawire` directory**:
    ```
    cd pyawire
    ```

2.  **Development Setup**:
    If you need to build or install the wrapper in development mode:
    ```
    # Build extension (if needed)
    python build_extension.py --only-if-changed
    
    # Install in editable mode (typically already done)
    pip install -e .
    ```

3.  **Running Examples**:
    To run the capture example:
    ```
    python examples\capture.py
    ```
