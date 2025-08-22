import asyncio
import websockets

async def test_connection():
    try:
        async with websockets.connect('ws://YOUR_ESP32_IP:82') as websocket:
            await websocket.send("capture:TestUser")
            response = await websocket.recv()
            print(f"Response: {response}")
    except Exception as e:
        print(f"Error: {e}")

# Run the test
asyncio.get_event_loop().run_until_complete(test_connection())