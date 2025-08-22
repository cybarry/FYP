import asyncio
import websockets
import json
import numpy as np
from collections import defaultdict

# Store face data: {name: [list_of_face_vectors]}
face_database = defaultdict(list)
enrollment_in_progress = {}

async def handle_client(websocket):
    print("Client connected")
    try:
        async for message in websocket:
            print(f"Received message: {message}")
            
            if message == "get_faces":
                # Send all stored faces to client
                for name, vectors in face_database.items():
                    if vectors:  # Only send if we have vectors
                        # Send average vector for recognition
                        avg_vector = np.mean(vectors, axis=0)
                        face_data = {
                            "name": name,
                            "vector": avg_vector.tolist()
                        }
                        await websocket.send(f"face:{json.dumps(face_data)}")
                print("Sent all faces to client")
            
            elif message == "delete_all":
                face_database.clear()
                enrollment_in_progress.clear()
                await websocket.send("faces_cleared")
                print("All faces deleted")
            
            elif message.startswith("remove:"):
                name = message[7:]
                if name in face_database:
                    del face_database[name]
                    if name in enrollment_in_progress:
                        del enrollment_in_progress[name]
                    print(f"Removed face: {name}")
                    await websocket.send(f"removed:{name}")
                else:
                    await websocket.send(f"not_found:{name}")
            
            elif message.startswith("enroll:"):
                # Format: enroll:name:sample_number:vector_data
                parts = message.split(':', 3)
                if len(parts) == 4:
                    name = parts[1]
                    sample_number = int(parts[2])
                    vector_data = parts[3]
                    
                    # Parse the vector data
                    try:
                        vector_values = [float(x) for x in vector_data.split(',') if x.strip()]
                        if not vector_values:
                            await websocket.send(f"enroll_error:empty_vector:{sample_number}")
                            continue
                            
                        vector = np.array(vector_values)
                        
                        # Store the sample
                        if name not in enrollment_in_progress:
                            enrollment_in_progress[name] = []
                        
                        enrollment_in_progress[name].append(vector)
                        
                        print(f"Enrolled sample {sample_number} for: {name}, vector length: {len(vector)}")
                        
                        # Check if we have enough samples
                        if len(enrollment_in_progress[name]) >= 5:
                            # Calculate average of all samples
                            avg_vector = np.mean(enrollment_in_progress[name], axis=0)
                            face_database[name] = enrollment_in_progress[name]  # Store all samples
                            del enrollment_in_progress[name]  # Clear temporary storage
                            
                            print(f"Enrollment complete for: {name} with {len(face_database[name])} samples")
                            await websocket.send(f"enroll_complete:{name}")
                        else:
                            await websocket.send(f"enroll_continue:{name}:{sample_number + 1}")
                            
                    except ValueError as e:
                        print(f"Error parsing vector data: {e}")
                        await websocket.send(f"enroll_error:{str(e)}:{sample_number}")
                else:
                    print(f"Invalid enroll message format: {message}")
                    await websocket.send("enroll_error:invalid_format")
            
            elif message.startswith("recognize:"):
                # Format: recognize:vector_data
                vector_data = message[10:]
                
                try:
                    # Parse the vector data
                    vector_values = [float(x) for x in vector_data.split(',') if x.strip()]
                    if not vector_values:
                        await websocket.send("recognition_error:empty_vector")
                        continue
                        
                    vector = np.array(vector_values)
                    
                    # Simple recognition by comparing with stored vectors
                    best_match = None
                    best_similarity = -1
                    
                    for name, vectors in face_database.items():
                        if not vectors:
                            continue
                            
                        # Use the first vector for simplicity, or average all
                        # For better accuracy, you could compare against all samples
                        stored_vector = vectors[0]  # Using first sample
                        
                        # Calculate cosine similarity
                        dot_product = np.dot(vector, stored_vector)
                        norm_vector = np.linalg.norm(vector)
                        norm_stored = np.linalg.norm(stored_vector)
                        
                        if norm_vector > 0 and norm_stored > 0:
                            similarity = dot_product / (norm_vector * norm_stored)
                            
                            if similarity > best_similarity:
                                best_similarity = similarity
                                best_match = name
                    
                    # Threshold for recognition (adjust as needed)
                    if best_match and best_similarity > 0.6:  # 60% similarity threshold
                        response = f"recognized:{best_match}:{best_similarity:.2f}"
                        await websocket.send(response)
                        print(f"Recognized: {best_match} with similarity {best_similarity:.2f}")
                    else:
                        await websocket.send("not_recognized")
                        print("Face not recognized")
                        
                except ValueError as e:
                    print(f"Error parsing recognition data: {e}")
                    await websocket.send(f"recognition_error:{str(e)}")
            
            else:
                print(f"Unknown message: {message}")
                await websocket.send("unknown_command")
    
    except websockets.exceptions.ConnectionClosed as e:
        print(f"Client disconnected: {e}")
    except Exception as e:
        print(f"Error in handle_client: {e}")

async def main():
    # Start the server
    server = await websockets.serve(handle_client, "0.0.0.0", 8080)
    print("Face data server started on port 8080")
    print("Waiting for connections...")
    
    # Keep the server running
    await server.wait_closed()

if __name__ == "__main__":
    asyncio.run(main())