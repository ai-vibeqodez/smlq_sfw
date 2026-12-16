"""The mock mode names its own fixtures, never the production model choices.

The WireMock double answers a fixed chat body and a fixed embedding vector. Mock configs must therefore name the
fixture identities explicitly: an embedding provider that inherits a production model and dimension breaks as soon as
that model changes, and a model change must not force edits to mock mode at all.
"""

import json
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
MOCK_CHAT = "mock-chat"
MOCK_EMBEDDING = "mock-embedding"
MOCK_CONFIGS = (
    "app/config.local-wiremock.json.example",
    "app/config.local-docker-wiremock.json.example",
)


def effective(path: pathlib.Path) -> dict:
    """The config with its one-level `extends` applied, objects merged and arrays replaced as the loader does."""
    document = json.loads(path.read_text(encoding="utf-8"))
    parent = document.pop("extends", None)
    if parent is None:
        return document
    return merge(json.loads((path.parent / parent).read_text(encoding="utf-8")), document)


def merge(base: dict, override: dict) -> dict:
    merged = dict(base)
    for key, value in override.items():
        if isinstance(value, dict) and isinstance(merged.get(key), dict):
            merged[key] = merge(merged[key], value)
        else:
            merged[key] = value
    return merged


class MockFixtureTests(unittest.TestCase):
    def test_the_embedding_fixture_names_its_own_model(self) -> None:
        fixture = json.loads((ROOT / "tools/wiremock/__files/llm/embeddings-success.json").read_text(encoding="utf-8"))
        self.assertEqual(fixture["model"], MOCK_EMBEDDING)

    def test_every_chat_fixture_names_its_own_model(self) -> None:
        for path in sorted((ROOT / "tools/wiremock/mappings").glob("chat-completions*.json")):
            body = json.loads(path.read_text(encoding="utf-8")).get("response", {}).get("jsonBody")
            if isinstance(body, dict) and "model" in body:
                with self.subTest(path.name):
                    self.assertEqual(body["model"], MOCK_CHAT)

    def test_every_mock_template_uses_the_fixture_identities_and_dimension(self) -> None:
        fixture = json.loads((ROOT / "tools/wiremock/__files/llm/embeddings-success.json").read_text(encoding="utf-8"))
        dimension = len(fixture["data"][0]["embedding"])
        for name in MOCK_CONFIGS:
            with self.subTest(name):
                config = effective(ROOT / name)
                llm = config["llm"]
                self.assertTrue(llm["use_mock"])
                self.assertEqual(len(llm["providers"]), 1)
                self.assertEqual((llm["providers"][0]["name"], llm["providers"][0]["model"]),
                                 ("local-chat", MOCK_CHAT))
                self.assertEqual(len(llm["embedding_providers"]), 1)
                embedding = llm["embedding_providers"][0]
                self.assertEqual((embedding["name"], embedding["model"], embedding["dimension"]),
                                 ("local-embed", MOCK_EMBEDDING, dimension))


if __name__ == "__main__":
    unittest.main()
