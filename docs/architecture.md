# How TEKITO works

How typed keys become text: what happens to the data at each step, and the method used there. Written against version 1.2.0. Numbers marked *illustrative* show how a calculation goes; they are not measured values. All other numbers come from the code or the Data Packs.

## 1. Overview

Every mode follows the same pattern. TEKITO **generates** what the keys could mean, **scores** each candidate by how likely it is, then **decides** what to show and what to commit. Most scores are log probabilities, so evidence from different sources is combined by adding. What the user picks feeds back into later scores.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/01-overview-of-the-data-flow-dark.svg">
  <img src="images/architecture/01-overview-of-the-data-flow-light.svg" alt="Overview of the data flow" width="100%">
</picture>

Figure 1. Three modes, one shape. Purple: shared data. Red: the feedback loop from what the user picks.

## 2. English: a noisy-channel spelling corrector

TEKITO treats a typo as a word sent through a noisy channel, the hand. It looks for the word *w* that best explains the keys typed *k*, among the words around it:

```text
score(w) = log₁₀ P(w) + log₁₀ P(k | w) + 1.5 · log₁₀ [ P(w | words around) / P(w) ]
```

The first term is how common the word is, the second how likely the hand turns *w* into *k*, and the third how much likelier the words before and after make *w* than usual. The context term counts for less than a full probability would (a weight chosen on the English development sets), as the phrase data is small next to the word counts. The highest score wins; what the user chose before then moves candidates up or down.

### Step 1. Generate: SymSpell's symmetric deletes

Comparing the typed word with every dictionary word would be too slow. Instead, TEKITO lists every word's deletions of up to two letters, as 32-bit hashes in one sorted array (8 bytes an entry). At lookup, it makes the same deletions of what was typed and finds them by binary search. Any two words within two edits share a deletion. Each match is then checked with the real edit distance, where a swap of neighbouring letters (teh → the) counts as one edit (optimal string alignment).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/02-symmetric-delete-lookup-dark.svg">
  <img src="images/architecture/02-symmetric-delete-lookup-light.svg" alt="Symmetric delete lookup" width="100%">
</picture>

Figure 2. SymSpell. Other generators add candidates SymSpell cannot find: known misspellings, words typed without spaces (seeyouonmonday), writing rules (i → I, dont → don't, iphone → iPhone), slang, the user's words, and the likely next word.

### Step 2. Score: three terms added

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/03-candidate-scores-as-waterfall-bars-dark.svg">
  <img src="images/architecture/03-candidate-scores-as-waterfall-bars-light.svg" alt="Candidate scores as waterfall bars" width="100%">
</picture>

Figure 3. Read each row left to right from 0: the word's frequency, minus its slip cost, plus its context gain; the vertical mark is the total. Frequencies are the real values from the frequency pack; slip costs and context gains are *illustrative*. Slip costs come from the typo channel, estimated from typos people fixed. Context gains come from the phrase pack (interpolated absolute discounting).

### Step 3. Decide: correct only when it is safe

The best-scoring word is not always applied. A wrong correction costs the user more than a missed one, so Space and punctuation apply a change only through the gate below. Everything else is offered in the list.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/04-correction-decision-flow-dark.svg">
  <img src="images/architecture/04-correction-decision-flow-light.svg" alt="Correction decision flow" width="100%">
</picture>

Figure 4. The Space gate (`AutoApplyPolicy`). Text inside a URL, address, path or identifier, and password, URL, e-mail and number fields, are never corrected. Enter puts in no fix: it commits the word as shown, and also goes on to the application as a new line unless the user picked the word from the list.

## 3. Japanese: from keys to the best path through a lattice

### Step 1. Keys → readings, including slips

The romaji table turns keys into kana one key at a time, holding keys that a longer romaji could still start. Slips are handled as a noisy channel, like English. Each kind of slip has a cost in nats, −ln of how likely it is where it could happen: a neighbouring key 6.9 (about one in a thousand), a vowel, っ or a long vowel left out 5.5, two keys swapped 4.1. Slips are put right in two ways:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/05-two-ways-slips-are-put-right-dark.svg">
  <img src="images/architecture/05-two-ways-slips-are-put-right-light.svg" alt="Two ways slips are put right" width="100%">
</picture>

Figure 5. Slip kinds: a neighbouring key, any other key, a key left out, added, doubled or swapped, and the Japanese ones (ん, っ, long vowels, one vowel for another). Their order was checked against real edit data (JWTD v2), and their costs and gates were tuned on development sets.

### Step 2. The lattice and the Viterbi search

For the reading, TEKITO looks up every dictionary word that covers every span. These words form a graph, the lattice. A path from start to end is one way to write the sentence. Its cost is the sum of the **word costs** (how common each word is) and the **connection costs** between neighbours (from a matrix indexed by the parts of speech on each side, as in Mozc). Viterbi dynamic programming finds the cheapest path without trying every path. During the search, neighbours that go together more often than chance get a bonus (pointwise mutual information, from the language model). After the search, each phrase's alternatives are reordered by what the rest of the sentence says:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/06-lattice-for-kisyanikiita-dark.svg">
  <img src="images/architecture/06-lattice-for-kisyanikiita-light.svg" alt="Lattice for kisyanikiita" width="100%">
</picture>

Figure 6. *Illustrative costs.* The thick path, 記者 → に → 聞いた, is the cheapest. A real lattice also holds shorter words for every span (き, 木, 社…). The search keeps the best few sentences (N-best) and splits the result into phrases with Mozc's segmentation rules. Each phrase keeps its own alternatives for the candidate list.

## 4. The sentence check and the AI

The lattice scores words and their neighbours, but not whole sentences. So the best few sentences are read again by a small neural language model, the **sentence check**, with int8 weights that are memory-mapped and run inside the DLL over SentencePiece word pieces. The engine supports both the v1 LSTM pack (`TKRR` v1) and the v2 self-normalized causal Transformer pack (`TKRR` v2), selecting version-matched combiner weights automatically. For v2 packs, shared sentence prefixes reuse cached key-value states in a prefix trie with batched int8 GEMM across prefill and trie levels, a longer preceding context window is read (falling back to recently committed text in apps that do not expose surrounding text), and a second pass recombines multi-phrase fixes that each beat the first sentence. A sentence's score combines the model's log probability, its lattice rank prior, conversion signals and topic preservation; the first sentence is replaced only when another scores better by a margin. If the user chose an AI model, the larger **AI model** (TekitoAI.exe, ONNX Runtime) reads them as well. A model trained for conversion also reads the reading and writes a few sentences of its own.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/07-reranking-the-n-best-sentences-dark.svg">
  <img src="images/architecture/07-reranking-the-n-best-sentences-light.svg" alt="Reranking the N-best sentences" width="100%">
</picture>

Figure 7. *Illustrative scores.* Shorter bars are better (higher scores).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/08-timeline-of-an-asynchronous-ai-check-dark.svg">
  <img src="images/architecture/08-timeline-of-an-asynchronous-ai-check-light.svg" alt="Timeline of an asynchronous AI check" width="100%">
</picture>

Figure 8. The AI never blocks typing. Its answer replaces what is shown only if the composition is unchanged and the AI's sentence beats the shown one by the margin. Only Enter in Mix waits for an answer, briefly, as the text is committed right after. The model is loaded once, in its own process, instead of in every application.

## 5. Live conversion

With live conversion on, the text is converted on every key. To keep it from flickering, phrases already shown stay as they are; only the part after them is converted again, and a phrase is read by the sentence check before it stays. After a 200 ms pause, the whole text is converted again, as Space converts it: slips, the sentence check and the AI.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/09-live-conversion-timeline-dark.svg">
  <img src="images/architecture/09-live-conversion-timeline-light.svg" alt="Live conversion timeline" width="100%">
</picture>

Figure 9. *Illustrative sequence.* The pause is `kRefinePauseMs` = 200 ms. Mix has its own live conversion.

## 6. Mix: deciding the language of each chunk

In Mix, each chunk of keys up to a Space is either English or Japanese. TEKITO decides with a **logistic model**. Each of 39 pieces of evidence adds a fitted weight to a score *z*, the log-odds of English: does romaji read all of it, is it a known English word, does it have a written form of its own (GitHub), how English its letter sequences look, what the chunks before were. The probability of English is the sigmoid of *z*. The weights were fitted on 16,998 chunks from the development Mix sets, with the held-out sets kept out. When Space is pressed, 33 of the pieces count; the other 6 are about the chunks after, and count when the whole sentence is judged on Enter, with a second set of weights.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/10-evidence-contributions-for-two-chunks-dark.svg">
  <img src="images/architecture/10-evidence-contributions-for-two-chunks-light.svg" alt="Evidence contributions for two chunks" width="100%">
</picture>

Figure 10. The weights are the real fitted values (`kSpaceWeights`). *Illustrative:* which pieces fire for these two chunks, and the letter-odds value; only the main pieces are shown. "Letter odds" sums, letter by letter, how much likelier each letter is after the two before it in English spellings than in romaji.

An English chunk gets English candidates, as in Auto. A Japanese chunk is converted as in Japanese mode. The chunks are held, not committed, until Enter. Then the sentence is judged again as a whole and joined: a space goes only between two English words, and Japanese and punctuation join what is before them (今日はGitHubに).

## 7. Learning from the user

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/11-learning-decay-and-rules-dark.svg">
  <img src="images/architecture/11-learning-decay-and-rules-light.svg" alt="Learning decay and rules" width="100%">
</picture>

Figure 11. Old habits fade, so a new preference takes over (`kLearningHalfLife` = 90 days). Learning is kept in memory while typing and written when the text service deactivates.

## 8. Inside Windows: one key press

An input method runs inside the application the user types in. TSF asks about each key twice: first whether TEKITO wants it, then to handle it. All edits happen in an edit session that TSF grants. The candidate list is drawn on a thread of its own, so a slow application never delays it.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/12-sequence-diagram-of-one-key-dark.svg">
  <img src="images/architecture/12-sequence-diagram-of-one-key-light.svg" alt="Sequence diagram of one key" width="100%">
</picture>

Figure 12. In older edit controls that reach TSF only through the compatibility layer (CUAS), a key let through after committing could arrive before the committed word. There, TEKITO eats the key, commits, and sends the same key again.

Each application loads its own instance of TEKITO, so the instances share state through a small block of named shared memory: the current mode, Secret mode, and counters that say "mode / settings / dictionary / learning changed". When Settings saves, it increments a counter; each instance compares the counters on its next key and reloads what changed.

## 9. Data access: memory-mapped and searched in place

An input method is loaded into dozens of processes. Loading hundreds of MB of dictionaries into each one would be too much. So most Data Packs are not parsed into memory: the files are mapped read-only and searched where they lie, and the OS keeps one copy of each page for all processes. Two English packs are the exception. The word list is read once per process, on a background thread, to build the SymSpell index (8 bytes an entry). The phrase pack keeps every 256th key in memory and reads the rows in between from the file.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/architecture/13-memory-mapping-and-binary-search-in-a-sorted-file-dark.svg">
  <img src="images/architecture/13-memory-mapping-and-binary-search-in-a-sorted-file-light.svg" alt="Memory mapping and binary search in a sorted file" width="100%">
</picture>

Figure 13. Rows from the frequency pack. A sorted TSV needs no index: the search works on the mapped bytes. Binary formats (the Japanese dictionary, the connection matrix, the language model, the sentence check's weights) are mapped the same way. The Japanese dictionary checks the bounds of every read, so a damaged file gives fewer words, not a crash.

### Summary of methods

| Step | Method | Data it uses |
| --- | --- | --- |
| English candidates | SymSpell symmetric deletes (OSA distance), misspelling tables, writing rules, run-together splitting | word list, misspellings |
| English ranking | noisy channel: log frequency + log slip probability + weighted context gain (n-grams, interpolated absolute discounting) | frequency, typo channel, phrase |
| English decision | rule gate: apply a fix only when exactly one is safe | keyboard geometry |
| Romaji and slips | table reader; slips in the lattice, and as a noisy channel (kana LSTM + sentence model), costs in nats | romaji table, kana model |
| Japanese conversion | word lattice + Viterbi + N-best with PMI; alternatives reordered by topics, homophones, collocations, English ties | dictionaries, connection matrix, language model |
| Sentence check | small neural LM over word pieces — v1 LSTM or v2 self-normalized Transformer with prefix-trie KV cache and batched int8 GEMM (mapped, in-process), version-matched combiner weights, replace by margin | reranker pack |
| AI check (optional) | larger LM in ONNX Runtime, separate process, asynchronous, replace by margin | AI model packs |
| Mix language | logistic regression over 39 pieces of evidence; a second weight set on Enter | letter odds, word lists, fitted weights |
| Learning | English: decaying counts (90-day half-life); Japanese: chosen-first with half-weight pass-overs | user.db |
