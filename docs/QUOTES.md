# ArnoldC keyword quote audit

Every phrase in `src/front/keywords.def` was checked against the films before the 2.0 keyword freeze (M9, December 2026). This file records each one: where the line comes from, who says it, and how close the keyword is to what is actually said on screen. The 32 phrases of ArnoldC 1.x and the error banner are listed too, but they are never renamed: changing them would break 1.x programs. For the ArnoldC 2 phrases the audit replaced the weakest ones before the freeze; see [Decisions](#decisions-for-the-weak-arnoldc-2-phrases).

The keyword reference itself is [KEYWORDS.md](KEYWORDS.md). The plan behind the phrases is in [REWRITE_PLAN.md](REWRITE_PLAN.md), §5.

## How to read the tables

- **Verdict**:
  - **VERIFIED**: the words of the phrase are spoken in the film, in this order, ignoring punctuation and capitals. The phrase may be part of a longer line (`IF IT BLEEDS` is part of "If it bleeds, we can kill it."). A speaker other than Schwarzenegger's character counts, and the Context column names who it is.
  - **CLOSE**: a real line from the film with a small change in wording, such as a different word, a moved word or a spelling. A phrase that joins two real lines never spoken together (`BULLSHIT BECAUSE I'M GOING TO SAY PLEASE`) is CLOSE too, not VERIFIED, since its words are not spoken in this order.
  - **PARAPHRASE**: the idea is from the film, but nobody says these words. A tagline counts as a paraphrase.
  - **INVENTED**: no line in the film matches. This includes film titles and puns.
- **Line in the film**: the line as spoken, when it differs from the phrase or adds context. Only short lines are quoted.
- **Sources**: where the line was checked. The sources are, in order of trust:
  - **subtitles**: a transcript built from the film's subtitles, the closest thing to the audio;
  - **Wikiquote**: the film's page;
  - **script**: the shooting script on IMSDb, which is a draft and only used to tell who speaks a line;
  - **1.x clip**: the scene link that ArnoldC 1.x's README gave for the phrase. Their titles were checked in December 2026; some videos are gone.

  When sources disagree on a word, the Notes column says so, and the line is worth checking against the film itself.
- **Since**: `1.x` for the legacy phrases (never renamed), `2` for the ArnoldC 2 phrases.
- **Confidence** in `keywords.def` follows the verdict: `CONF_V` VERIFIED, `CONF_L` CLOSE, `CONF_P` PARAPHRASE, `CONF_I` INVENTED.

Some contexts say *(speaker inferred from context)*. In those cases the subtitles confirm the words, but no source names the speaker, so the speaker is taken from the surrounding dialogue.

## Summary

| Verdict | 1.x phrases and banner | ArnoldC 2 phrases | Total |
|---|---:|---:|---:|
| VERIFIED | 30 | 50 | 80 |
| CLOSE | 3 | 4 | 7 |
| PARAPHRASE | 0 | 1 | 1 |
| INVENTED | 0 | 6 | 6 |
| **All** | **33** | **61** | **94** |

These are the 94 phrases of `keywords.def` after the audit's renames, and they match its `CONF_*` fields (`make check-docs` checks every verdict and these counts against `keywords.def`). `THERE IS NO BATHROOM` (VERIFIED) is not in `keywords.def` and is counted [separately](#phrases-matched-outside-keywordsdef). Before the audit the ArnoldC 2 column was 62 phrases: 47 VERIFIED, 4 CLOSE, 3 PARAPHRASE and 8 INVENTED (counting the else-if as CLOSE throughout); the three renames turned two INVENTED phrases and one PARAPHRASE into VERIFIED ones, and the removed alias was a PARAPHRASE ([Decisions](#decisions-for-the-weak-arnoldc-2-phrases)).

## Decisions for the weak ArnoldC 2 phrases

The rules for this audit (M9 decision (e)) were as follows:

- An ArnoldC 2 phrase rated PARAPHRASE or INVENTED may be replaced before the freeze, but only by a VERIFIED line.
- The new line must fit the phrase's role and read naturally in code.
- It must not collide with another phrase. It may not be a prefix of another phrase, and no other phrase may be a prefix of it.
- It must not be a single word, because single words become soft keywords.
- It must be a clear improvement.

Everything else is kept. The 1.x phrases are never renamed.

| Phrase | Verdict | Outcome | Why |
|---|---|---|---|
| `ICE TO SEE YOU` | INVENTED | **renamed** to `IT CAN'T BE BARGAINED WITH` | The Terminator (1984): Kyle Reese describes the Terminator, "It can't be bargained with. It can't be reasoned with." Subtitles and Wikiquote agree word for word. The old phrase is a fan pun that the film does not contain (the plan rated it 'likely'). The new one is a famous line, and it says exactly what a constant is: a value nobody can talk into changing. `IT CAN'T BE BARGAINED WITH LIVES: i32 YOU SET US UP 3` reads naturally. The ice theme stays on the `const` qualifier, EVERYTHING FREEZES. |
| `SEPARATED AT BIRTH` | INVENTED | **renamed** to `WE'RE BASICALLY THE SAME` | Twins (1988): Julius to Vincent, "We're twins. We're basically the same." Subtitles and Wikiquote agree. The old closer is not said in the film. The new closer is the sentence right after the opener, WE'RE TWINS, in the same scene, the way LIVING TISSUE OVER A METAL ENDOSKELETON follows I'M A CYBERNETIC ORGANISM. It also describes a union: every member is basically the same storage. |
| `MY DADDY IS` | PARAPHRASE | **renamed** to `MY DAD IS` | Kindergarten Cop (1990): the children answer Kimble's game, "My dad is a gynecologist...". Subtitles and Wikiquote agree. The children never say "my daddy is"; they say "my dad is" (and "my dad repairs cars"). The new phrase is their actual words in the scene that WHO IS YOUR DADDY AND WHAT DOES HE DO opens, so the whole switch family becomes VERIFIED. It reads just as well: `MY DAD IS 1, 2`. |
| `I'M CYBERNETIC ORGANISM` | PARAPHRASE | **removed** (alias) | Terminator 2 (1991): every source has "I'm a cybernetic organism", with A. This alias exists because the film was thought to drop the A. It does not drop it here: the only source that drops an A does so in the closer ("living tissue over metal endoskeleton"). The alias doubled a VERIFIED phrase and its stated reason was wrong, so it was removed before the freeze rather than freezing a second spelling. |
| `WHISPER TO THE HAND` | INVENTED | keep | A deliberate pun on the 1.x print phrase TALK TO THE HAND. The pair is easy to learn, and no line in the films is about printing without a newline. |
| `POINT BLANK` | INVENTED | keep | A short, readable pun for pointers (`POINT BLANK i32`). No line in the films names a pointer. |
| `PUMPING IRON` | INVENTED | keep | The title of Schwarzenegger's own documentary, and a good name for 'how heavy is this type'. A line would not be clearer. |
| `TRUE LIES` | INVENTED | keep | The title of a Schwarzenegger film, and the obvious name for a type whose values are true and false (1.x's @NO PROBLEMO and @I LIED). |
| `ONE MORE REP` | INVENTED | keep | Gym language from the world of Pumping Iron. The words actually spoken there ("One more, Eddie.") are too generic to be a keyword. |
| `REMEMBER IT FOR YOU WHOLESALE` | INVENTED | keep | From the title of the story Total Recall is based on, so it still points at the film, and REMEMBER fits memory allocation. No Total Recall line means 'allocate'. |
| `ONLY THEIR MOTHER CAN TELL THEM APART` | PARAPHRASE | keep | The exact tagline of Twins, and it means what xor computes: which bits tell two values apart. No line in the film says this. |

The renames were applied across the repository with no compatibility alias (there was no stable release to stay compatible with), and `tools/keywords.lock` was regenerated after them, before the 2.0.0 tag. The old spellings are now errors (`tests/lang/m9/quotes/old_spellings.arnoldc`); `MY DADDY IS` and `I'M CYBERNETIC ORGANISM` get a fix-it to the new phrase. The confidence fields of the other ArnoldC 2 phrases in `keywords.def` were updated to the verdicts below.

Collision check for the three new phrases (each was lexed with the 2.0.0-m8 compiler, `--emit=tokens`, before the rename: each lexed as plain words, so no existing phrase forms inside it):

- `IT CAN'T BE BARGAINED WITH`: no phrase starts with the word IT (IT'S is a different word, because the apostrophe belongs to the word). CAN'T is an apostrophe word and was never a valid identifier, so no existing program contains the sequence and nothing that lexed before changes. A lone `IT` still backs off to an identifier.
- `WE'RE BASICALLY THE SAME`: it shares only the first word with WE'RE TWINS and differs at the second word. Neither is a prefix of the other. WE'RE was never an identifier.
- `MY DAD IS`: it replaces MY DADDY IS, the only phrase starting with MY, so no phrase shares a prefix with it. The words can appear in a 1.x atom list (`DO IT NOW f MY DAD IS`), where they are split back into identifiers with W0001, exactly as MY DADDY IS was.

The ArnoldC 2 phrases rated CLOSE are kept as they are. The rules allow replacing only PARAPHRASE and INVENTED phrases, and a small change in wording is not worth breaking the phrase's familiar form.

| Phrase | Line in the film |
|---|---|
| `REMEMBER WHEN I SAID I'D KILL YOU LAST` | Remember, Sully, when I promised to kill you last? |
| `IF I'M NOT ME THEN WHO THE HELL AM I` | Okay, then if I'm not me, who the hell am I? |
| `EVERYBODY CHILL` | All right, everyone! Chill. |

## Phrases by film

The tables list the phrases as they are after the audit. The four spellings the audit replaced or removed are in [Decisions](#decisions-for-the-weak-arnoldc-2-phrases) with their old verdicts: `ICE TO SEE YOU` (a fan pun on Robin's "Nice to see you" in Batman & Robin, INVENTED), `SEPARATED AT BIRTH` (Twins, INVENTED), `MY DADDY IS` (Kindergarten Cop, PARAPHRASE) and the alias `I'M CYBERNETIC ORGANISM` (Terminator 2, PARAPHRASE).

### Pumping Iron (1977)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `MILK IS FOR BABIES` | 2 | type alias `i8` | Arnold, asked whether he drinks milk | VERIFIED | Milk is for babies; when you grow up, you have to drink beer. | [Wikiquote][pumping-wq], [subtitles][pumping-sub] |  |
| `PUMPING IRON` | 2 | `sizeof` expression | the film's title, not a line | INVENTED |  | [Wikipedia][pumping-wp] | Title of Schwarzenegger's bodybuilding documentary. |
| `ONE MORE REP` | 2 | `while` step clause | gym slang in the spirit of the film's training scenes | INVENTED | One more, Eddie. | [subtitles][pumping-sub] | Closest spoken line: a trainer's "One more, Eddie." The words ONE MORE REP are not said. |

### Conan the Barbarian (1982)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `CRUSH YOUR ENEMIES` | 2 | `enum` opener | Conan answers "What is best in life?" | VERIFIED | To crush your enemies, see them driven before you... | [Wikiquote][conan-wq], [subtitles][conan-sub] | Opener and closer are the two ends of the same answer. |
| `HEAR THE LAMENTATION OF THEIR WOMEN` | 2 | `enum` closer | the end of the same answer | VERIFIED | ...and to hear the lamentation of their women! | [subtitles][conan-sub], [Wikiquote][conan-wq] | Wording disputed: the subtitle transcript has "lamentation" (the phrase as spelled); Wikiquote and IMDb transcribe "lamentations". Worth a clip check. |

### Conan the Destroyer (1984)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `ENOUGH TALK` | 1.x | ends a 1.x assignment chain | Conan, when enemies demand the girl | VERIFIED | Enough talk! | [Wikiquote][destroyer-wq], [subtitles][destroyer-sub], [1.x clip](https://www.youtube.com/watch?v=rk9WHasIZk0) |  |

### The Terminator (1984)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `I'LL BE BACK` | 1.x | `return` | the Terminator at the police station front desk | VERIFIED |  | [Wikiquote][t1-wq], [subtitles][t1-sub] | 1.x clip link is gone (the video `-YEG9DgRHhA` is private). |
| `PHASED PLASMA RIFLE IN THE` | 2 | array type opener (`[`) | the Terminator orders weapons in the gun shop | VERIFIED | A phased plasma rifle in the 40-watt range. | [Wikiquote][t1-wq], [subtitles][t1-sub], [script][t1-script] | The size expression takes the place of "40". Sources disagree on a word: the IMSDb script (a draft) has "phased plasma pulse-laser"; the subtitles and Wikiquote have "phased plasma rifle", the phrase as spelled. |
| `WATT RANGE` | 2 | array type closer (`]`) | the same line | VERIFIED |  | [Wikiquote][t1-wq], [subtitles][t1-sub] |  |
| `SARAH CONNOR` | 2 | address-of (prefix `&`) | the Terminator at the door of each Sarah Connor in the phone book | VERIFIED | Sarah Connor? | [subtitles][t1-sub] |  |
| `IT CAN'T BE BARGAINED WITH` | 2 | constant declaration | Kyle Reese tells Sarah what the Terminator is | VERIFIED | It can't be bargained with. It can't be reasoned with. | [Wikiquote][t1-wq], [subtitles][t1-sub] | Spoken by Kyle Reese. Replaced ICE TO SEE YOU in M9. |
| `I'M A FRIEND OF SARAH CONNOR` | 2 | extern prefix | the Terminator at the police station desk | VERIFIED | I'm a friend of Sarah Connor. I was told she was here. | [Wikiquote][t1-wq], [subtitles][t1-sub] |  |
| `COME WITH ME IF YOU WANT TO LIVE` | 2 | `import` | Kyle Reese to Sarah (T1); the Terminator to Sarah (T2) | VERIFIED |  | [Wikiquote][t1-wq], [subtitles][t1-sub], [T2 subtitles](https://www.springfieldspringfield.co.uk/movie_script.php?movie=terminator-2-judgment-day) | Spoken by Kyle Reese in T1 and by Schwarzenegger's Terminator in T2. |

### Commando (1985)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `LET OFF SOME STEAM BENNET` | 1.x | `>` | Matrix after impaling Bennett on a steam pipe | CLOSE | Let off some steam, Bennett. | [Wikiquote][commando-wq], [subtitles][commando-sub], [1.x clip](https://www.youtube.com/watch?v=19R2fDXCzcM) | 1.x spells the name BENNET; the character is Bennett. Legacy phrase, never renamed. |
| `I LET HIM GO` | 1.x | `%` | Matrix to Cindy, after dropping Sully off a cliff | VERIFIED |  | [Wikiquote][commando-wq], [subtitles][commando-sub], [1.x clip](https://www.youtube.com/watch?v=ybJWKZB0Erk&t=6m59s) |  |
| `@I LIED` | 1.x | `false` | Matrix, just before he drops Sully | VERIFIED | I lied. | [Wikiquote][commando-wq], [subtitles][commando-sub], [1.x clip](https://www.youtube.com/watch?v=_wk-jT9rn-8) |  |
| `DON'T DISTURB MY FRIEND HE'S DEAD TIRED` | 2 | `continue` | Matrix to the flight attendant, about the guard whose neck he broke | VERIFIED | Don't disturb my friend, he's dead tired. | [Wikiquote][commando-wq], [subtitles][commando-sub] |  |
| `LET'S PARTY` | 2 | label (`goto` target) | Matrix challenges Bennett to the final fight | VERIFIED | Come on, Bennett. Let's party! | [Wikiquote][commando-wq], [subtitles][commando-sub] |  |
| `REMEMBER WHEN I SAID I'D KILL YOU LAST` | 2 | `defer` | Matrix dangles Sully over the cliff | CLOSE | Remember, Sully, when I promised to kill you last? | [Wikiquote][commando-wq], [subtitles][commando-sub] | The film has PROMISED and names Sully; the phrase keeps the meaning (do this last). Earlier line: "That's why I'm going to kill you last." |

### Predator (1987)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `GET TO THE CHOPPER` | 1.x | assignment | Dutch sends Anna to the helicopter | VERIFIED | Get to the chopper! | [Wikiquote][predator-wq], [subtitles][predator-sub], [1.x clip](https://www.youtube.com/watch?v=-9-Te-DPbSE) |  |
| `STICK AROUND` | 1.x | `while` | Dutch, after pinning a guerrilla to a post with a machete | VERIFIED | Stick around. | [Wikiquote][predator-wq], [subtitles][predator-sub], [1.x clip](https://www.youtube.com/watch?v=wDztrw_0N8M) |  |
| `KNOCK KNOCK` | 1.x | `&&` | Dutch knocks down a door during the camp raid | VERIFIED | Knock-knock. | [Wikiquote][predator-wq], [subtitles][predator-sub], [1.x clip](https://www.youtube.com/watch?v=ZQ_Q2b_aXjk) |  |
| `YOU SET US UP` | 1.x | variable initialiser | Dutch confronts Dillon after the raid | VERIFIED | You set us up. It's all bullshit, all of it. | [subtitles][predator-sub], [1.x clip](https://www.youtube.com/watch?v=lwqzA6F7nws) |  |
| `BULLSHIT` | 1.x | `else` (soft keyword) | Dutch to Dillon ("...you're just like the rest of us") | VERIFIED | Bullshit. You're just like the rest of us. | [subtitles][predator-sub], [script][predator-script], [1.x clip](https://www.youtube.com/watch?v=c4psKYpfnYs) | The shooting script gives the line to SCHAEFER (Dutch). |
| `DO IT NOW` | 1.x | call | Dutch taunts the Predator in the final fight | VERIFIED | Come on! Do it now! Kill me! | [subtitles][predator-sub], [1.x clip](https://www.youtube.com/watch?v=HGhP3p6lI3U) |  |
| `COME ON DO IT` | 2 | `do`-`while` opener | the same taunt | VERIFIED | Come on! Come on! Do it! Do it! | [subtitles][predator-sub] | Same words, the film puts exclamation marks between them. Also said in Last Action Hero and The Running Man. |
| `YOU'RE ONE UGLY MOTHERFUCKER` | 2 | type alias `i32` | Dutch first sees the Predator unmasked | VERIFIED | You're one... ugly motherfucker! | [Wikiquote][predator-wq], [subtitles][predator-sub] |  |
| `DILLON! YOU SON OF A BITCH` | 2 | print a line to stderr | Dutch greets Dillon with an arm-wrestling handshake | VERIFIED |  | [Wikiquote][predator-wq], [subtitles][predator-sub] |  |
| `IF IT BLEEDS` | 2 | ternary condition | Dutch, after finding the Predator's blood | VERIFIED | If it bleeds, we can kill it. | [Wikiquote][predator-wq], [subtitles][predator-sub] | The ternary splits one line in two. |
| `WE CAN KILL IT` | 2 | ternary then-branch | the same line | VERIFIED |  | [Wikiquote][predator-wq], [subtitles][predator-sub] |  |

### The Running Man (1987)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `IT'S SHOWTIME` | 1.x | begin main | Richards bursts into the studio for the finale | VERIFIED | It's showtime! | [Wikiquote][running-wq], [subtitles][running-sub], [1.x clip](https://www.youtube.com/watch?v=TKTL2EDTFSo) |  |
| `HEY CHRISTMAS TREE` | 1.x | declare variable | Richards taunts the light-covered stalker Dynamo | VERIFIED | Hey, light head! Hey, Christmas tree! | [subtitles][running-sub], [1.x clip](https://www.youtube.com/watch?v=PZwwqjcEDUQ) |  |
| `BECAUSE I'M GOING TO SAY PLEASE` | 1.x | `if` | Richards to Amber ("Why should I?") | VERIFIED |  | [subtitles][running-sub], [1.x clip](https://www.youtube.com/watch?v=MiB7GLyvvJQ) |  |
| `HE HAD TO SPLIT` | 1.x | `/` | Richards, asked what happened to Buzzsaw | VERIFIED |  | [Wikiquote][running-wq], [subtitles][running-sub], [1.x clip](https://www.youtube.com/watch?v=9VHtuqXZQeo) |  |
| `WHAT A HOTHEAD` | 2 | `<<` | Richards, after setting the stalker Fireball alight | VERIFIED | What a hothead. | [subtitles][running-sub] |  |
| `@PLAIN ZERO` | 2 | zero value (null) | Richards, after killing the stalker Subzero | VERIFIED | Here is Subzero. Now plain zero. | [subtitles][running-sub] |  |

### Twins (1988)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `YOU HAVE NO RESPECT FOR LOGIC` | 1.x | end `if` | Julius to a thug with an axe | VERIFIED |  | [Wikiquote][twins-wq], [subtitles][twins-sub], [1.x clip](https://youtu.be/uGstM8QMCjQ?t=1m23s) |  |
| `WE'RE TWINS` | 2 | `union` opener | Julius to Vincent (said several times) | VERIFIED | We're twins. We're basically the same. | [Wikiquote][twins-wq], [subtitles][twins-sub] |  |
| `WE'RE BASICALLY THE SAME` | 2 | `union` closer | Julius to Vincent, right after "We're twins." | VERIFIED | We're twins. We're basically the same. | [Wikiquote][twins-wq], [subtitles][twins-sub] | Replaced SEPARATED AT BIRTH (INVENTED: not said in the film) in M9. |
| `ONLY THEIR MOTHER CAN TELL THEM APART` | 2 | `^` (bitwise xor) | the film's poster tagline | PARAPHRASE |  | [Wikiquote][twins-wq] | Exact tagline, but marketing copy, not dialogue. |

### Kindergarten Cop (1990)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY` | 1.x | read an integer from stdin | Kimble questions the class | CLOSE | I'm going to ask you a bunch of questions. I want to have them answered immediately. | [subtitles][kcop-sub] | Legacy phrase, never renamed. 1.x clip link is gone (the video `1mC9eOqsyTg` is private). |
| `GET UP` | 1.x | `+` | Kimble arrests Crisp at the start of the film | VERIFIED | Put your hands on your head and get up! | [subtitles][kcop-sub] | 1.x gave no scene; any of many "Get up!" lines would do (also The Running Man: "Laughlin, get up!"). |
| `SHUT UP` | 2 | line comment | Kimble loses his temper with the class | VERIFIED | SHUT UP! | [Wikiquote][kcop-wq], [subtitles][kcop-sub] |  |
| `IT'S NOT A TUMOR` | 2 | `!=` | Kimble, when a boy fears his headache might be a tumor | VERIFIED | It's not a tumor! It's not a tumor at all. | [Wikiquote][kcop-wq], [subtitles][kcop-sub] |  |
| `I'M A COP YOU IDIOT` | 2 | cast | Kimble to the police officers who take him for the suspect | VERIFIED | I'm a cop, you idiot! | [Wikiquote][kcop-wq] | Not in the subtitle transcript used here. |
| `WHO IS YOUR DADDY AND WHAT DOES HE DO` | 2 | `switch` | Kimble starts a game with the class | VERIFIED | ...who is your daddy, and what does he do? | [Wikiquote][kcop-wq], [subtitles][kcop-sub] |  |
| `MY DAD IS` | 2 | `case` | the children answer Kimble | VERIFIED | My dad is a gynecologist... | [Wikiquote][kcop-wq], [subtitles][kcop-sub] | Replaced MY DADDY IS (PARAPHRASE: the children never say "my daddy is") in M9. |
| `YOU LACK DISCIPLINE` | 2 | `default` case | Kimble's first speech to the class | VERIFIED | You kids are soft. You lack discipline. | [Wikiquote][kcop-wq], [subtitles][kcop-sub] |  |
| `STOP WHINING` | 2 | end `switch` | the same speech | VERIFIED | Come on! Stop whining! | [Wikiquote][kcop-wq], [subtitles][kcop-sub] |  |
| `GET OUT` | 2 | `break` | Kimble, told the fire alarm was taken for another drill | VERIFIED | Well, get out! | [Wikiquote][kcop-wq], [subtitles][kcop-sub] | Also Terminator Genisys: "Get out!" |

### Total Recall (1990)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `GIVE THESE PEOPLE AIR` | 1.x | non-void method marker | Quaid, held by Cohaagen, demands he turn the air back on | VERIFIED | You got what you want. Give these people air. | [subtitles][recall-sub], [1.x clip](https://www.youtube.com/watch?v=WANa9Oku-JM) |  |
| `GET YOUR ASS TO MARS` | 1.x | assign a call's result | Hauser's recorded message to Quaid | VERIFIED |  | [Wikiquote][recall-wq], [subtitles][recall-sub], [1.x clip](https://www.youtube.com/watch?v=HkkibBYm2WI) |  |
| `YOU ARE NOT YOU YOU ARE ME` | 1.x | `==` | Hauser's recorded message to Quaid | VERIFIED | You are not you. You are me. | [subtitles][recall-sub] | 1.x clip link is gone (the video `A1-wUV0-_JY` is unavailable). |
| `CONSIDER THAT A DIVORCE` | 1.x | `\|\|` | Quaid shoots Lori | VERIFIED |  | [Wikiquote][recall-wq], [subtitles][recall-sub], [1.x clip](https://www.youtube.com/watch?v=RYtQMhnBtTw) |  |
| `WHAT THE FUCK DID I DO WRONG` | 1.x | error banner; panic | Quaid, ambushed by his co-worker Harry after Rekall | VERIFIED |  | [subtitles][recall-sub], [1.x clip](https://www.youtube.com/watch?v=oGcRTJK43OM) |  |
| `TWO WEEKS` | 2 | counting loop (`for`) | Quaid's fat-lady disguise at Mars customs | VERIFIED | Two weeks. | [Wikiquote][recall-wq], [subtitles][recall-sub] | Spoken by the disguise (Quaid inside it); the disguise glitches repeating it. |
| `OPEN YOUR MIND` | 2 | dereference (prefix `*`) | Kuato to Quaid | VERIFIED | Open your mind. | [subtitles][recall-sub] | Spoken by Kuato, not by Schwarzenegger's character. |
| `IF I'M NOT ME THEN WHO THE HELL AM I` | 2 | `typedef` | Quaid to Lori, after she admits their marriage was implanted | CLOSE | Okay, then if I'm not me, who the hell am I? | [subtitles][recall-sub] | The film says THEN before IF. |
| `SEE YOU AT THE PARTY` | 2 | `goto` | Quaid to Richter, whose arms are torn off at the lift | VERIFIED | See you at the party, Richter! | [subtitles][recall-sub] |  |
| `REMEMBER IT FOR YOU WHOLESALE` | 2 | zeroed heap allocation | from the title of the source story, "We Can Remember It for You Wholesale" (Philip K. Dick, 1966) | INVENTED |  | [Wikipedia][recall-wp] | Not said in the film. |

### Terminator 2: Judgment Day (1991)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `LISTEN TO ME VERY CAREFULLY` | 1.x | declare method | the Terminator to Dyson (also John to the Terminator) | VERIFIED | Now listen to me very carefully. | [subtitles][t2-sub], [script][t2-script], [1.x clip](https://www.youtube.com/watch?v=uCwrOpnyXeo) | The shooting script gives the Dyson line to the TERMINATOR. |
| `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE` | 1.x | method parameter | the Terminator arrives at the biker bar | VERIFIED | I need your clothes, your boots, and your motorcycle. | [Wikiquote][t2-wq], [subtitles][t2-sub], [1.x clip](https://www.youtube.com/watch?v=FWmH9ylqYYQ) |  |
| `HASTA LA VISTA, BABY` | 1.x | end method | the Terminator shatters the frozen T-1000 | VERIFIED |  | [Wikiquote][t2-wq], [subtitles][t2-sub], [1.x clip](https://www.youtube.com/watch?v=Hhm7aWp8gvc) |  |
| `@NO PROBLEMO` | 1.x | `true` | the Terminator tries out John's slang | VERIFIED | No problemo. | [Wikiquote][t2-wq], [subtitles][t2-sub], [1.x clip](https://www.youtube.com/watch?v=CtNb1dnEaSQ) |  |
| `GET DOWN` | 1.x | `-` (also prefix negate) | the Terminator to John in the mall corridor, before he fires at the T-1000 | VERIFIED | Get down. | [subtitles][t2-sub], [script][t2-script], [1.x clip](https://www.youtube.com/watch?v=7Ox0Ehq-FRQ) |  |
| `HE'LL LIVE` | 2 | decrement (`x--`) | the Terminator, after shooting a guard in the leg | VERIFIED |  | [Wikiquote][t2-wq], [subtitles][t2-sub] |  |
| `I'M A CYBERNETIC ORGANISM` | 2 | `struct` opener | the Terminator explains what he is to John | VERIFIED | I'm a cybernetic organism. | [Wikiquote][t2-wq], [subtitles][t2-sub], [script][t2-script] |  |
| `LIVING TISSUE OVER A METAL ENDOSKELETON` | 2 | `struct` closer | the same explanation | VERIFIED | Living tissue over a metal endoskeleton. | [Wikiquote][t2-wq], [script][t2-script], [subtitles][t2-sub] | Wording disputed: Wikiquote, TV Tropes and the shooting script have "over a metal"; the subtitle transcript has "over metal endoskeleton". Worth a clip check. |
| `TRUST ME` | 2 | assert | the Terminator, when John reminds him he swore not to kill | VERIFIED | Trust me. | [Wikiquote][t2-wq], [subtitles][t2-sub] |  |
| `STAY HERE` | 2 | static local | the Terminator to John and Sarah in the Cyberdyne lobby | VERIFIED | Stay here. I'll be back. | [Wikiquote][t2-wq], [subtitles][t2-sub] |  |

### Last Action Hero (1993)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `NOT TO BE` | 2 | `!` (logical not) | Slater as Hamlet in Danny's daydream | VERIFIED | To be, or not to be. Not to be. | [Wikiquote][lah-wq] |  |
| `BIG MISTAKE` | 2 | type alias `i64` | Slater as Hamlet, to Claudius (and elsewhere in the film) | VERIFIED | Big mistake. | [Wikiquote][lah-wq], [subtitles][lah-sub] |  |

### Junior (1994)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `DO IT AGAIN` | 2 | `do`-`while` closer | Alex after his first dance (speaker inferred from context) | VERIFIED | I loved it. Let's do it again. | [subtitles][junior-sub] | The phrase was chosen as an invention (plan: I); this verbatim line was found by the audit. |

### True Lies (1994)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `HERE IS MY INVITATION` | 1.x | first operand of a 1.x assignment chain | Harry at the chateau gate, asked for his invitation | VERIFIED | Sure. Here is my invitation. | [subtitles][truelies-sub], [script][truelies-script], [1.x clip](https://www.youtube.com/watch?v=RrPXRkJ_P90) | Wording disputed: the subtitle transcript has "Here is"; the shooting script and the 1.x clip's title have "Here's". Legacy phrase, never renamed. |
| `YOU'RE FIRED` | 1.x | `*` | Harry launches the missile Aziz hangs from | VERIFIED | You're fired! | [Wikiquote][truelies-wq], [subtitles][truelies-sub], [1.x clip](https://www.youtube.com/watch?v=lf3Kyv_iaNs) |  |
| `THEY WERE ALL BAD` | 2 | `&` (bitwise and) | Harry, asked under truth serum whether he has killed anyone | VERIFIED | Yeah, but they were all bad. | [subtitles][truelies-sub] |  |
| `TRUE LIES` | 2 | type alias `bool` | the film's title, not a line | INVENTED |  | [Wikipedia][truelies-wp] | Not said in the film. |

### Eraser (1996)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `YOU'VE JUST BEEN ERASED` | 2 | `free` | Kruger, on the phone to a villain | VERIFIED |  | [Wikiquote][eraser-wq], [subtitles][eraser-sub] |  |

### Jingle All the Way (1996)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `IT'S TURBO TIME` | 2 | increment (`x++`) | Howard, in the Turbo Man suit at the parade | VERIFIED |  | [subtitles][jingle-sub] | Also the toy's catchphrase in the film. |

### Batman & Robin (1997)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `CHILL` | 1.x | end loop (soft keyword) | Mr. Freeze crashes the charity gala | VERIFIED | All right, everyone! Chill. | [Wikiquote][batman-wq], [subtitles][batman-sub] | 1.x clip link is gone. |
| `EVERYBODY CHILL` | 2 | `>>` | the same line | CLOSE | All right, everyone! Chill. | [Wikiquote][batman-wq], [subtitles][batman-sub] | The film says EVERYONE. |
| `COOL PARTY` | 2 | `\|` (bitwise or) | Mr. Freeze leaves the gala with the diamond (speaker inferred from context) | VERIFIED | Thanks. Good night. Cool party! | [subtitles][batman-sub] |  |
| `TONIGHT HELL FREEZES OVER` | 2 | `~` (bitwise not) | Mr. Freeze before he freezes Gotham | VERIFIED | Tonight, hell freezes over! | [subtitles][batman-sub] |  |
| `THE ICE AGE` | 2 | type alias `f64` | Mr. Freeze in the museum fight | VERIFIED | What killed the dinosaurs? The Ice Age! | [Wikiquote][batman-wq], [subtitles][batman-sub] |  |
| `EVERYTHING FREEZES` | 2 | `const` type qualifier | Mr. Freeze to a museum guard | VERIFIED | In this universe, there's only one absolute. Everything freezes. | [Wikiquote][batman-wq], [subtitles][batman-sub] |  |

### Terminator 3: Rise of the Machines (2003)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `TALK TO THE HAND` | 1.x | print line | the Terminator to a male stripper | VERIFIED |  | [subtitles][t3-sub], [1.x clip](https://www.youtube.com/watch?v=dQ6m8ztEzfA) |  |
| `YOU HAVE BEEN TERMINATED` | 1.x | end main | the Terminator rams a fuel cell into the T-X (speaker inferred from context) | CLOSE | You are terminated. | [subtitles][t3-sub], [1.x clip](https://www.youtube.com/watch?v=iy_BBBGBpqA) | The 1.x clip is titled "YOU ARE TERMINATED!". The Terminator (1984) has Sarah's "You're terminated, fucker!". Legacy phrase, never renamed. |
| `I'M AN OBSOLETE DESIGN` | 2 | `<=` | the Terminator explains that the T-X outclasses him | VERIFIED | Unlikely. I'm an obsolete design. | [Wikiquote][t3-wq], [subtitles][t3-sub] |  |

### Escape Plan (2013)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `YOU HIT LIKE A VEGETARIAN` | 2 | `<` | Rottmayer to Breslin in a staged fight (speaker inferred from context) | VERIFIED | You hit like a vegetarian. | [subtitles][escape-sub] |  |

### Terminator Genisys (2015)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `I'M OLD NOT OBSOLETE` | 2 | `>=` | the Guardian ("Pops") to Kyle Reese | VERIFIED | I'm old, not obsolete. | [Wikiquote][genisys-wq], [subtitles][genisys-sub] |  |

### Terminator: Dark Fate (2019)

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `I WON'T BE BACK` | 2 | exit the process | Carl (the T-800) tells Dani what he told his family: his past has caught up with him | VERIFIED | And... I won't be back. | [Wikiquote][darkfate-wq], [subtitles][darkfate-sub] |  |

### No film line

| Phrase | Since | Role | Context | Verdict | Line in the film | Sources | Notes |
|---|---|---|---|---|---|---|---|
| `WHISPER TO THE HAND` | 2 | print without a newline | a quieter TALK TO THE HAND | INVENTED |  |  | Deliberate pun on the legacy print phrase. |
| `POINT BLANK` | 2 | pointer type (`*`) | a pun on pointer | INVENTED |  | [Running Man subtitles](https://www.springfieldspringfield.co.uk/movie_script.php?movie=running-man-the) | The words occur only incidentally, in a newscast in The Running Man ("shot at point blank range"). |
| `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE` | 2 | `else if` | the 1.x else phrase followed by the 1.x if phrase | CLOSE |  |  | Composite of two VERIFIED lines from two films (Predator; The Running Man), never spoken in this order, so it is CLOSE by the legend above (M9 review: it was first counted as VERIFIED because each part is). |

## Phrases matched outside keywords.def

`THERE IS NO BATHROOM`, the `void` type alias, is not in keywords.def: `parse_type.c` matches it word by word on identifiers (see the comment in keywords.def).

| Phrase | Role | Film | Context | Verdict | Line in the film | Sources |
|---|---|---|---|---|---|---|
| `THERE IS NO BATHROOM` | type alias `void` | Kindergarten Cop (1990) | Kimble's first speech to the class | VERIFIED | There is no bathroom! | [Wikiquote][kcop-wq], [subtitles][kcop-sub] |

Intrinsics (`@min`, `@inline`, ...) and the contextual words `FROM`, `UNTIL`, `BY`, `IN` and `AS` are not phrases and are not quotes, so they are not audited.

## Sources

Each film's subtitle transcript, Wikiquote page and shooting script are listed below. The YouTube scene links are the ones from the ArnoldC 1.x README.

[batman-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=batman-robin
[batman-wq]: https://en.wikiquote.org/wiki/Batman_%26_Robin_(film)
[commando-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=commando
[commando-wq]: https://en.wikiquote.org/wiki/Commando_(1985_film)
[conan-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=conan-the-barbarian
[conan-wq]: https://en.wikiquote.org/wiki/Conan_the_Barbarian_(1982_film)
[darkfate-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=terminator-dark-fate
[darkfate-wq]: https://en.wikiquote.org/wiki/Terminator:_Dark_Fate
[destroyer-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=conan-the-destroyer
[destroyer-wq]: https://en.wikiquote.org/wiki/Conan_the_Destroyer
[eraser-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=eraser
[eraser-wq]: https://en.wikiquote.org/wiki/Eraser_(film)
[escape-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=escape-plan
[genisys-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=terminator-genisys
[genisys-wq]: https://en.wikiquote.org/wiki/Terminator_Genisys
[jingle-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=jingle-all-the-way
[junior-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=junior
[kcop-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=kindergarten-cop
[kcop-wq]: https://en.wikiquote.org/wiki/Kindergarten_Cop
[lah-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=last-action-hero
[lah-wq]: https://en.wikiquote.org/wiki/Last_Action_Hero
[predator-script]: https://imsdb.com/scripts/Predator.html
[predator-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=predator
[predator-wq]: https://en.wikiquote.org/wiki/Predator_(film)
[pumping-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=pumping-iron
[pumping-wp]: https://en.wikipedia.org/wiki/Pumping_Iron
[pumping-wq]: https://en.wikiquote.org/wiki/Pumping_Iron
[recall-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=total-recall
[recall-wp]: https://en.wikipedia.org/wiki/We_Can_Remember_It_for_You_Wholesale
[recall-wq]: https://en.wikiquote.org/wiki/Total_Recall_(1990_film)
[running-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=running-man-the
[running-wq]: https://en.wikiquote.org/wiki/The_Running_Man_(1987_film)
[t1-script]: https://imsdb.com/scripts/Terminator.html
[t1-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=terminator-the
[t1-wq]: https://en.wikiquote.org/wiki/The_Terminator
[t2-script]: https://imsdb.com/scripts/Terminator-2-Judgement-Day.html
[t2-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=terminator-2-judgment-day
[t2-wq]: https://en.wikiquote.org/wiki/Terminator_2:_Judgment_Day
[t3-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=terminator-3-rise-of-the-machines
[t3-wq]: https://en.wikiquote.org/wiki/Terminator_3:_Rise_of_the_Machines
[truelies-script]: https://imsdb.com/scripts/True-Lies.html
[truelies-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=true-lies
[truelies-wp]: https://en.wikipedia.org/wiki/True_Lies
[truelies-wq]: https://en.wikiquote.org/wiki/True_Lies
[twins-sub]: https://www.springfieldspringfield.co.uk/movie_script.php?movie=twins
[twins-wq]: https://en.wikiquote.org/wiki/Twins_(1988_film)
