import httpx
from fastapi import FastAPI, Request
from fastapi.responses import StreamingResponse

app = FastAPI()
OLLAMA_URL = "http://localhost:11434/api/chat"

@app.post("/v1/messages")
async def translate_messages(request: Request):
    body = await request.json()
    model = body.get("model", "qwythos-9b")
    messages = body.get("messages", [])
    
    ollama_payload = {
        "model": model,
        "messages": messages,
        "stream": body.get("stream", False),
    }

    client = httpx.AsyncClient(timeout=60.0)
    if ollama_payload["stream"]:
        async def generator():
            async with client.stream("POST", OLLAMA_URL, json=ollama_payload) as resp:
                async for chunk in resp.aiter_text():
                    yield chunk
        return StreamingResponse(generator(), media_type="text/event-stream")
    else:
        resp = await client.post(OLLAMA_URL, json=ollama_payload)
        data = resp.json()
        content = data.get("message", {}).get("content", "")
        return {
            "id": "msg_local",
            "type": "message",
            "role": "assistant",
            "content": [{"type": "text", "text": content}],
            "model": model,
            "stop_reason": "end_turn",
            "usage": {"input_tokens": 10, "output_tokens": 10},
        }

if __name__ == "__main__":
    import uvicorn
    uvicorn.run(app, host="127.0.0.1", port=8000)
