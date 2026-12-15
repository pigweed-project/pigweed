# Python API reference (autodoc)

How to contribute to Pigweed's Sphinx `autodoc`-based Python API reference.

See `//docs/sphinx/style/python.rst` (`API documentation`) for the canonical
style rules and `//docs/sphinx/contributing/docs/build.rst` for adding Python
targets to the docs build.

## Documenting attributes and constants

Use Sphinx's `#:` doc comment syntax (parsed as reStructuredText) for constants,
class/instance attributes, dataclass fields, and enum members—either on line(s)
immediately before the definition or inline on the same line (single-line only):

```python
#: Multi-line doc comment before definition.
MAX_RETRIES = 3
DEFAULT_TIMEOUT_S = 5.0  #: Single-line inline doc comment.
```

## Hiding non-public constructors

For classes or exceptions that callers never instantiate directly (for example,
handles whose `__init__` accepts internal/private types), add
`:exclude-members: __init__` to `.. autoclass::` or `.. autoexception::`.
`//docs/sphinx/conf.py` omits both the `__init__` method and the class-header
constructor signature when `__init__` is excluded.
