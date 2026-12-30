
Bump pyawire/pyproject.toml version if not already done:

    [project]
    ...
    version = "X.X.X"

Tag current commit:
    
    git tag -a vX.X.X -m "Release version X.X.X"
    
Push tag to origin:

    git push origin vX.X.X


The [PyPI workflow](.github/workflows/pypi.yml) will automatically build and publish a new version of pyawire to PyPI when a
new tag is pushed to the repository.

Publish a GitHub release for the tag. The [Windows workflow](.github/workflows/awireapps-windows.yml)
will build both apps and attach `AlphaWire-X.X.X-Windows-x64.zip` automatically.
