
Bump pyawire/pyproject.toml version if not already done:

    [project]
    ...
    version = "X.X.X"

Tag current commit:
    
    git tag -a vX.X.X -m "Release version X.X.X"
    
Push tag to origin:

    git push origin vX.X.X


The ```.github/workflows/pypi.yml``` workflow will automatically build and publish a new version of pyawire to PyPI when a
new tag is pushed to the repository.

The [awireapps-windows.yml](.github/workflows/awireapps-windows.yml) workflow will build the windows UI.  Attach this to the release on Github.
