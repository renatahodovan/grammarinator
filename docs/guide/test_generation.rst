===============
Test Generation
===============

.. toctree::
  :hidden:

  listeners
  models
  transformers
  serializers

After :doc:`constructing a fuzzer<fuzzer_building>` and, if desired,
:doc:`creating a population<population>`, the ``grammarinator-generate``
utility or the ``grammarinator-generate-<name>`` binaries can be used to
generate test cases based on the format specified in the input grammar.

Test generation is performed by *creators*, which implement various strategies
such as generating new trees, mutating existing ones, or recombining inputs.

The available creators are listed below.

.. list-table::
   :header-rows: 1

   * - Creator
     - Description
   * - :meth:`~grammarinator.tool.GeneratorTool.generate`
     - Generate a new tree from scratch.
   * - :meth:`~grammarinator.tool.GeneratorTool.regenerate_rule`
     - Regenerate a randomly selected subtree of an existing test case.
   * - :meth:`~grammarinator.tool.GeneratorTool.switch_alternative_keep_children`
     - Regenerate a rule node so that a different alternative is chosen at a
       randomly selected alternation, while reusing the old subtrees of the
       rule node in place of the newly generated ones of the same rule (e.g.,
       ``a + b`` may become ``a * b``).
   * - :meth:`~grammarinator.tool.GeneratorTool.delete_quantified`
     - Randomly remove an optional quantified subtree.
   * - :meth:`~grammarinator.tool.GeneratorTool.replicate_quantified`
     - Replicate a repeatable subtree multiple times at random sibling
       positions.
   * - :meth:`~grammarinator.tool.GeneratorTool.replicate_with_variation`
     - Replicate a repeatable subtree multiple times at random sibling
       positions, and regenerate a random rule node in each copy.
   * - :meth:`~grammarinator.tool.GeneratorTool.shuffle_quantifieds`
     - Shuffle the subtrees of a randomly chosen quantifier node.
   * - :meth:`~grammarinator.tool.GeneratorTool.hoist_rule`
     - Select two nodes with the same name in an ancestor-descendant
       relationship and replace the ancestor with the descendant.
   * - :meth:`~grammarinator.tool.GeneratorTool.pump_recursion`
     - Select two nodes with the same name in an ancestor-descendant
       relationship and repeat the part of the tree between them a random
       number of times, nested into each other (the inverse of
       ``hoist_rule``).
   * - :meth:`~grammarinator.tool.GeneratorTool.interchange_rule`
     - Select two nodes with the same name in an ancestor-descendant
       relationship and interchange their children that are not on the path
       between them (e.g., the headers of two nested loops or the names of two
       nested tags).
   * - :meth:`~grammarinator.tool.GeneratorTool.copy_header`
     - Select two nodes with the same name in an ancestor-descendant
       relationship and replace the children of the descendant that are not on
       the path between them with a copy of those of the ancestor.
   * - :meth:`~grammarinator.tool.GeneratorTool.swap_local_nodes`
     - Randomly swap two compatible, non-overlapping subtrees within a single
       test case.
   * - :meth:`~grammarinator.tool.GeneratorTool.copy_local_node`
     - Replace a random subtree with a copy of another compatible subtree of
       the same test case. (Currently disabled.)
   * - :meth:`~grammarinator.tool.GeneratorTool.insert_local_node`
     - Insert a randomly chosen quantified subtree into another compatible
       quantifier node, while preserving quantifier limits.
   * - :meth:`~grammarinator.tool.GeneratorTool.lift_item`
     - Move a quantified subtree from a quantifier node to an ancestor
       quantifier node of the same kind (e.g., move a statement out of a loop).
   * - :meth:`~grammarinator.tool.GeneratorTool.sink_item`
     - Move a quantified subtree from a quantifier node into a descendant
       quantifier node of the same kind (the inverse of ``lift_item``).
   * - :meth:`~grammarinator.tool.GeneratorTool.merge_names`
     - Rewrite all tokens of a lexer rule that share a text to another text
       of the same lexer rule from the same test case (e.g., rename an
       identifier to another one already in use).
   * - :meth:`~grammarinator.tool.GeneratorTool.split_names`
     - Rewrite some, but not all, tokens of a lexer rule that share a text to
       another text of the same lexer rule, either from the same test case or
       newly generated (the inverse of ``merge_names``).
   * - :meth:`~grammarinator.tool.GeneratorTool.unrestricted_delete`
     - Randomly delete a subtree rooted at any rule node, without additional
       constraints.
   * - :meth:`~grammarinator.tool.GeneratorTool.unrestricted_hoist_rule`
     - Replace an ancestor rule node with one of its descendants, without
       compatibility checks.
   * - :meth:`~grammarinator.tool.GeneratorTool.replace_node`
     - Recombine two trees at random compatible node positions (sharing the
       same name) by replacing a recipient subtree with a donor subtree.
       Not supported by the AFL++ integration.
   * - :meth:`~grammarinator.tool.GeneratorTool.insert_quantified`
     - Select two compatible quantifier nodes from two trees. If the recipient
       quantifier is not full, insert a random child from the donor quantifier
       at a random position.
       Not supported by the AFL++ integration.

   * - ``libfuzzer_mutate()``
     - LibFuzzer integration-only mutator that applies libFuzzer's built-in
       random mutations on mutable token nodes.
   * - ``replace_from_pool()``
     - AFL++ integration-only mutator that replaces a random subtree with a
       compatible one chosen from a subtree pool constructed from previously
       generated trees.
   * - ``insert_quantified_from_pool()``
     - AFL++ integration-only mutator that inserts a compatible subtree into
       a quantifier node, selecting it from a subtree pool built from
       previously generated trees.
   * - ``replace_quantifier_from_pool()``
     - AFL++ integration-only mutator that replaces a whole quantifier node
       (i.e., all its repeated subtrees at once) with a compatible one chosen
       from the subtree pool.
   * - ``wrap_from_pool()``
     - AFL++ integration-only mutator that selects a subtree from the subtree
       pool that has the same rule as a random node of the test case and also
       contains that rule again, puts it in place of the node, and puts the
       node in place of the inner occurrence.
   * - ``regenerate_rare()``
     - AFL++ integration-only mutator that regenerates a random subtree like
       ``regenerate_rule()``, but prefers the alternatives that are the least
       represented in the subtree pool.


----------------
Python-based CLI
----------------

.. _grammarinator-generate:

.. describe:: The CLI of grammarinator-generate

.. runcmd:: python -m grammarinator.generate --help
   :syntax: none
   :replace: "generate.py/grammarinator-generate"

The ``grammarinator-generate`` utility requires a mandatory parameter which is
the reference to the generator class in the ``package.module.class`` format.
This means that the module (or package) of the class must be on the search
path for module files. If that is not the case, the appropriate directory
can be added to ``PYTHONPATH`` or specified using the ``--sys-path`` command
line argument.

The generation process starts from the rule specified by the ``--rule``
argument, or from the first parser rule if the ``--rule`` argument is not
provided.

The number of output test cases to be generated can be specified using the
``-n`` argument. The default value is ``1``, and it accepts both integers and
``inf`` for continuous generation.

The depth of the generated tree can be controlled using the ``--max-depth``
argument. If the generation cannot be performed within the provided depth,
an error will be raised.

The number of the output tokens (more precisiely, the number of the unlexer
rule calls during the generation) can be controlled using the ``--max-token``
argument. If the generation cannot be performed within the provided token
count, an error will be raised.

``--max-depth`` and ``--max-token`` can be defined at the same time. If
any of them is too strict by itself making the generation impossible, then
an error will be raised. However, if both of them are permissive enough
separately, but they are too strict together, then the limits will be
automatically updated to the minimal value that makes the generation possible.

The output test cases can be written to the file system using the ``--out``
argument, which allows the definition of the output file path. The filename
part of the path can contain the ``{id}``, ``{src}``, and ``{op}``
placeholders (using the syntax of Python's :meth:`str.format`), which will be
substituted by the generator with the index of the test case, the index of the
test case it was created from (or ``-`` if it was generated from scratch), and
the name of the generator, mutator, or recombiner that created it. (For
backward compatibility, ``%d`` is also accepted as an alias for ``{id}``.) If
the path ends with a directory separator, ``id={id},src={src},op={op}`` is
appended to it, which is also the default, with the ``tests`` subdirectory of
the current working directory. Alternatively, if the ``--stdout`` argument is
provided, the test cases will be printed to the standard output.

The behavior of the generator can be customized using :doc:`models <models>`
(``--model`` and ``--weights``), :doc:`listeners <listeners>` (``--listener``),
:doc:`transformers <transformers>` (``--transform``), and
:doc:`serializers <serializers>` (``--serialize``).

If a directory containing Grammarinator trees is specified using the
``--population`` argument and it is not empty, the utility enables the
:meth:`~grammarinator.tool.GeneratorTool.mutate` and
:meth:`~grammarinator.tool.GeneratorTool.recombine` operators for evolutionary
generation. If both ``--keep-trees`` and ``--population`` are set, the
generated trees will be saved to the population directory, allowing for
multiple modifications to be applied to the population items. Additionally,
if the population directory is empty but the ``--keep-trees`` argument is set,
the :meth:`~grammarinator.tool.GeneratorTool.generate` method will initialize
the population, enabling the use of mutation and recombination operators later
on.

To disable specific creator types, the ``--no-generate``, ``--no-mutate``,
``--no-recombine`` or ``no-grammar-violations`` arguments can be used. To
enable or disable specific operators, use the ``--allowlist`` or
``--blocklist`` arguments with the appropriate names from the creators table
above. Those creators will be enabled that are in the allowlist but not in
the blocklist. As default, allowlist contains all the possible creators and
blocklist is empty.

To decrease the number of potentially duplicated test cases, use the
memoization functionality, which maintains a cache with parametrizable item
count (``--memo-size``) and gives at most ``--unique-attempts`` to every
generation to produce an outcome not in the memo cache.

-------------
C++-based CLI
-------------

In addition to the Python command line tool, Grammarinator also supports test
generation via **compiled C++ executables**. These are generated using the
``grammarinator-process`` tool with the ``--language hpp`` option, followed by
:ref:`building the generator<cpp_compilation>`.

Once built, a standalone executable is created with the name
``grammarinator-generate-<name>``, where ``<name>`` corresponds to the
generator class (e.g., ``grammarinator-generate-html``).

The C++ binary exposes a command-line interface that is **similar** to
``grammarinator-generate`` in terms of supported command line arguments
(max depth, max tokens, output pattern, population directory, etc.), but with
one key difference:

In the C++ backend, the generator class, :doc:`model class <models>`,
:doc:`listeners <listeners>`, :doc:`serializer <serializers>` and
:doc:`transformer <transformers>` are statically compiled into the binary.
These cannot be specified at runtime -- the binary is fully self-contained in
this regard. The rest of the generation parameters seen in
``grammarinator-generate``, such as output count, maximum depth, population
settings, etc., can be configured dynamically.

Example usage of a C++ generator::

  grammarinator-cxx/build/Release/bin/grammarinator-generate-html \
    -r htmlDocument -d 20 \
    -o examples/tests/test_%d.html -n 100

This command generates 100 HTML test cases using the ``htmlDocument`` start
rule, up to a maximum derivation depth of 20, and writes the results to the
``examples/tests/`` directory using a formatted file name.

..

    **Notes**

    - If you need to change the generator logic (e.g., use a different
      serializer or transformer), a new C++ binary must be rebuilt with
      those components linked in.
    - C++ binaries are useful in performance-critical or standalone fuzzing
      setups, including native
      :ref:`integration with libFuzzer<libfuzzer integration>` and
      :ref:`integration with AFL++<aflpp integration>`.
