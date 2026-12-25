# Shadow evaluation (#478)

KOs learns by default: the rule has the background quota, with tries of its own
([learning signal](cpu_learning_signal.md), #475). The training makes learned
weights ([cpu_learn.md](cpu_learn.md), #476), kept on disk
([cpu_weights.md](cpu_weights.md), #477).

**The model takes the quota only when it beats the rule on what really
happened, and gives it back when it does worse.**

## Scoring

Every step, the service computes both proposals: the rule's and the model's.
The experiences on disk ([cpu_experience.md](cpu_experience.md)) keep the
rule's proposal, the model's inputs and what followed.

An evaluation:

1. reads the newest 2048 records;
2. labels them with the learning signal: the step toward the target quota of
   each load, from what followed;
3. scores each record against its label: the rule's recorded proposal, and the
   model's, inferred again from the record's inputs with the weights under
   evaluation.

The error is `|proposal - label|` in steps of 5 points: 0 when it proposes the
label, 1 for 5 points off, up to 4. Each side's score is its mean error over
the records scored, in thousandths of a step (`rule_err`, `model_err`).

A record is scored only if all of these hold:

- it was written after the weights came: records before may be the ones they
  were trained on;
- it is newer than the last evaluation's records, so each verdict is on new
  data;
- it has a label, and both proposals.

## Handing over

Decided before measuring:

| Number | Value | Meaning |
|---|---|---|
| evaluation period | 300 s | one evaluation every 5 minutes |
| records for a verdict | 120 | fewer: `waiting`, and the streaks stay as they were |
| margin | 100 | the model's error must be at least 0.1 step lower than the rule's to win |
| wins to take | 3 in a row | at least 15 minutes of new records |
| after giving back | ×2 | the wins needed double after each giving back, up to 24 (2 hours) |
| losses to give back | 2 in a row | a loss: the model's error is higher than the rule's |
| no real gain | 2 | in charge: changes taken back by the pilot in one evaluation with no gain kept |

Each verdict is one of these:

- **win:** the model's error is at least 0.1 step below the rule's;
- **loss:** the model's error is above the rule's;
- **tie:** anything in between. A tie breaks a streak of wins but counts as no loss.

The gap between the two lines is the hysteresis: a model whose score stays near
the rule's never changes hands.

The wins needed double after each giving back. So `k` handovers need at least
`3 · (2^k − 1)` winning evaluations: in a day of evaluations at the margin, a
handful of changes at most. The host test runs 2000 evaluations at random
around the margin: 2 changes.

## In charge

With the model in charge, the active mode's checks ([cpu_adaptive.md](cpu_adaptive.md),
#83) stay. A lowering is kept only on a real gain in frame time, and is taken
back otherwise. The rule takes the quota back by itself when:

- the model loses 2 evaluations in a row (`worse`);
- in one evaluation the pilot took back 2 or more changes and kept no gain (`no-gain`): the
  model's lowerings do not help the program;
- the model stops loading or running (`failed`): checked by the service at
  every step, before the model acts;
- other weights come (`new-weights`): a new candidate, `cpuadapt model previous`,
  or any `cpuadapt model …`. **New weights always start in shadow.**

The model takes the quota only while KOs learns (`cpuadapt.mode=learn`, the rule
in charge with tries), and only with learned weights that loaded. When it gives
the quota back, the rule takes it again with tries. `cpuadapt observe` or
`cpuadapt active rule` take it from either at once, and the quota returns to
100% at once.

Every change of hands is in the log, with its reason:

```
CPU adaptive control: the model takes the quota (better: model error 412, rule 655, thousandths of a step, 284 records)
CPU adaptive control: the rule takes the quota back (worse: model error 702, rule 590, thousandths of a step, 301 records)
CPU adaptive control: the rule takes the quota back: new-weights
```

## Training

Once there are learned weights, a new candidate is trained only when they are
not good enough:

- they are in shadow, and lost the last evaluation;
- or they went 12 evaluations (1 hour) without a win.

A new candidate every 15 minutes would restart the shadow evaluation before it
could ever end. `cpuadapt train` always runs.

The evaluation's state lives in memory: after a reboot the weights start in
shadow again.

## Commands and state

| Command | What it does |
|---|---|
| `cpuadapt shadow` | an evaluation now, logged (`CPU shadow evaluation: win (model error 412, rule 655, 284 records), wins 1/3`) |
| `cpuadapt active model` | hands the quota to the learned weights without waiting for the evaluation, under the same conditions (learning, learned weights loaded); the evaluation goes on and gives it back if they do worse. For tests |

`cpuadapt` shows:

```
mode=learn|model ... shadow=win control_why=better wins=1/3 losses=0 evaluations=4 takes=0 gives=0
scored=284 rule_err=655 model_err=412 agree=190
```

- `shadow`: the last verdict (`none`, `waiting`, `win`, `tie`, `loss`).
- `control_why`: the reason of the last change of hands.
- `wins`: in a row, out of the number needed now.
- `takes` and `gives`: changes of hands; `gives` doubles the wins needed.
- `scored`, `rule_err`, `model_err`, `agree`: the last verdict's records.

## Tests

**Host** (`telemetry_tests`, [test_cpu_shadow.cpp](../tests/telemetry/test_cpu_shadow.cpp)), on made-up data:

- scoring counts only records after the weights came, newer than the last
  evaluation, with a label and both proposals;
- a worse model, or one inside the margin, never takes the quota in 1000
  evaluations;
- a clearly better one takes it after exactly 3 evaluations, keeps it while
  better, and loses it after 2 losses; it then needs 6 wins;
- no real gain gives it back at once, whatever the score;
- 2000 evaluations at random around the margin make 2 changes.

**QEMU** (`cpu-shadow-test`, [cpu_shadow_test.py](../../tools/cpu_shadow_test.py)), one boot on made-up experiences:

1. With the test weights there is nothing to evaluate, and `cpuadapt active model` is refused.
2. Trained weights start in shadow.
3. An evaluation scores at least 120 new records, and one verdict hands nothing over.
4. `cpuadapt active model` hands the quota over (logged), and `cpuadapt observe` brings it back to 100% at once.
5. Other weights with the model in charge make the service give the quota back by itself (logged).
